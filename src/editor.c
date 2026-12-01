#include "editor.h"
#include "clipboard.h"
#include "highlight.h"
#include "layout.h"
#include "search.h"
#include "syntax.h"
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
    UNDO_PAUSE_MS = 1000,    /* a pause in typing starts a new undo step */
    INDENT_SCAN_LINES = 200, /* lines inspected to guess tabs vs spaces */
    MULTI_CLICK_MS = 400     /* double / triple click interval */
};

static const Style STYLE_SELECTION = {.fg = COLOR_IDX(255), .bg = COLOR_IDX(25)};
static const Style STYLE_MATCH = {.fg = COLOR_IDX(16), .bg = COLOR_IDX(179)};

/* Colours of the token kinds (256-colour palette, readable on dark backgrounds). */
static const Style STYLE_SYNTAX[HL_COUNT] = {
    [HL_NONE] = {},
    [HL_COMMENT] = {.fg = COLOR_IDX(244)},
    [HL_STRING] = {.fg = COLOR_IDX(114)},
    [HL_NUMBER] = {.fg = COLOR_IDX(173)},
    [HL_KEYWORD] = {.fg = COLOR_IDX(170)},
    [HL_TYPE] = {.fg = COLOR_IDX(80)},
    [HL_CONSTANT] = {.fg = COLOR_IDX(209)},
    [HL_PREPROC] = {.fg = COLOR_IDX(176)},
    [HL_FUNCTION] = {.fg = COLOR_IDX(75)},
};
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

    size_t cur;    /* cursor: byte offset, always on a glyph boundary */
    size_t anchor; /* other end of the selection */
    bool has_sel;  /* selection = [min(anchor, cur), max(anchor, cur)) */
    int want_col;  /* column kept by Up/Down; -1 = use the cursor's */
    size_t top;    /* first visible line */
    int left;      /* first visible column (horizontal scroll) */
    int rows, cols;

    char message[160];
    bool message_error;
    bool quit, quit_armed;
    long long last_edit_ms;
    Str line; /* scratch: text of one line */

    Str clip;           /* internal clipboard */
    bool clip_linewise; /* copied as whole lines (Ctrl+C without a selection) */
    bool clip_fresh;    /* copied since editor_take_copy() last looked */

    long long last_click_ms;
    size_t last_click_pos;
    int clicks; /* 1, 2 (word) or 3 (line) */

    Highlighter hl; /* syntax colours; hl.syn is nullptr for plain text */

    /* Find bar (Ctrl+F) */
    bool finding;       /* the bar is open */
    Str query;          /* what is typed in it */
    size_t query_cur;   /* cursor in the query, in bytes */
    bool query_fresh;   /* prefilled: the first typed character replaces it */
    bool match_case;    /* Alt+C: case-sensitive even for a lower-case query */
    bool whole_word;    /* Alt+W */
    Matches matches;    /* all matches of the query; drawn while the bar is open */
    size_t match;       /* index of the current match */
    size_t find_origin; /* cursor when the bar opened: incremental search starts here */
    Str last_query;     /* for F3 / Shift+F3 after the bar is closed */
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

static bool sel_range(const Editor *e, size_t *from, size_t *to) {
    if (!e->has_sel || e->anchor == e->cur) return false;
    *from = e->anchor < e->cur ? e->anchor : e->cur;
    *to = e->anchor < e->cur ? e->cur : e->anchor;
    return true;
}

static void select_range(Editor *e, size_t from, size_t to) {
    e->anchor = from;
    move_to(e, to);
    e->has_sel = from != e->cur;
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

/* Delete the selection, if any. Returns whether there was one. */
static bool delete_selection(Editor *e) {
    size_t a, b;
    bool had = sel_range(e, &a, &b);
    if (had) erase(e, a, b);
    e->has_sel = false;
    return had;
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

/*
 * Pasted text replaces the selection and is one undo step; line breaks follow
 * the file's style. Whole lines copied without a selection are pasted above
 * the current line, like in most editors.
 */
static void paste(Editor *e, const char *text, size_t len) {
    if (len == 0) return;
    bool linewise = e->clip_linewise && !e->has_sel && len == e->clip.len &&
                    memcmp(text, e->clip.data, len) == 0;
    Str s = {};
    size_t from = 0;
    for (size_t i = 0; i < len; i++) {
        if (text[i] == '\n' && e->crlf && (i == 0 || text[i - 1] != '\r')) {
            str_append(&s, text + from, i - from);
            str_puts(&s, "\r\n");
            from = i + 1;
        }
    }
    str_append(&s, text + from, len - from);

    buffer_undo_break(e->buf);
    buffer_undo_begin(e->buf);
    delete_selection(e);
    if (linewise) {
        size_t line_start = buffer_line_start(e->buf, cur_line(e)), keep = e->cur - line_start;
        e->cur = line_start;
        insert(e, s.data, s.len);
        e->cur += keep; /* same place on the line, which moved down */
    } else {
        insert(e, s.data, s.len);
    }
    buffer_undo_end(e->buf);
    buffer_undo_break(e->buf);
    str_free(&s);
}

/* Lines touched by the selection (a selection ending at column 0 does not
 * include that line), or just the cursor's line. */
static void selected_lines(Editor *e, size_t *first, size_t *last) {
    size_t a, b;
    if (!sel_range(e, &a, &b)) {
        *first = *last = cur_line(e);
        return;
    }
    *first = buffer_line_of(e->buf, a);
    *last = buffer_line_of(e->buf, b);
    if (*last > *first && buffer_line_start(e->buf, *last) == b) (*last)--;
}

/* Tab / Shift+Tab on a multi-line selection: shift every line, keep them selected. */
static void shift_lines(Editor *e, bool out) {
    size_t first, last;
    selected_lines(e, &first, &last);
    buffer_undo_break(e->buf);
    buffer_undo_begin(e->buf);
    for (size_t l = first; l <= last; l++) {
        size_t start = load_line(e, l), n = 0;
        if (out) {
            if (e->line.len > 0 && e->line.data[0] == '\t')
                n = 1;
            else
                while (n < (size_t)TAB_WIDTH && n < e->line.len && e->line.data[n] == ' ') n++;
            if (n) buffer_delete(e->buf, start, n);
        } else if (e->line.len > 0) { /* empty lines stay empty */
            buffer_insert(e->buf, start, e->use_tabs ? "\t" : "    ",
                          e->use_tabs ? 1 : (size_t)TAB_WIDTH);
        }
    }
    buffer_undo_end(e->buf);
    buffer_undo_break(e->buf);
    select_range(e, buffer_line_start(e->buf, first), line_content_end(e, last));
}

/* Copy (or cut) the selection; without one, the whole current line. */
static void copy(Editor *e, bool cut) {
    size_t a, b;
    bool linewise = !sel_range(e, &a, &b);
    if (linewise) {
        size_t line = cur_line(e);
        a = buffer_line_start(e->buf, line);
        b = line + 1 < buffer_line_count(e->buf) ? buffer_line_start(e->buf, line + 1)
                                                 : buffer_length(e->buf);
        if (a == b) return;
    }
    str_clear(&e->clip);
    str_append(&e->clip, "", 0);
    buffer_for_each_chunk(e->buf, a, b - a, append_chunk, &e->clip);
    if (linewise && e->clip.data[e->clip.len - 1] != '\n') /* last line: make it a whole line */
        str_puts(&e->clip, e->crlf ? "\r\n" : "\n");
    e->clip_linewise = linewise;
    e->clip_fresh = true;

    size_t chars = 0;
    for (size_t i = 0; i < e->clip.len; i++)
        chars += ((unsigned char)e->clip.data[i] & 0xC0) != 0x80;
    if (cut) {
        buffer_undo_break(e->buf);
        erase(e, a, b);
        e->has_sel = false;
        buffer_undo_break(e->buf);
    }
    if (linewise)
        set_message(e, false, cut ? "Cut the line" : "Copied the line");
    else
        set_message(e, false, cut ? "Cut %zu characters" : "Copied %zu characters", chars);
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
    e->has_sel = false;
    move_to(e, at);
}

/* ------------------------------------------------------------------------ */
/* Find                                                                      */
/* ------------------------------------------------------------------------ */

/* Smart case: a query with an upper-case letter matches case-sensitively. */
static bool find_ignore_case(const Editor *e) {
    return !e->match_case && !search_has_upper(e->query.data, e->query.len);
}

static void select_match(Editor *e, size_t i) {
    e->match = i;
    e->anchor = e->matches.pos[i];
    e->cur = e->matches.pos[i] + e->matches.len;
    e->has_sel = true;
    e->want_col = -1;
}

/* Recompute the matches and select the first one at or after `from`. */
static void find_update(Editor *e, size_t from) {
    matches_find(&e->matches, e->buf, e->query.data, e->query.len, find_ignore_case(e),
                 e->whole_word);
    if (e->matches.n == 0) { /* nothing (yet): stay where the search started */
        e->has_sel = false;
        e->cur = e->find_origin;
        return;
    }
    size_t i = matches_at_or_after(&e->matches, from);
    select_match(e, i < e->matches.n ? i : 0);
}

static void find_step(Editor *e, bool backward) {
    size_t n = e->matches.n;
    if (n == 0) return;
    size_t i =
        backward ? (e->match == 0 ? n - 1 : e->match - 1) : (e->match + 1 == n ? 0 : e->match + 1);
    if (!backward && i == 0 && n > 1) set_message(e, false, "wrapped to the top");
    if (backward && i == n - 1 && n > 1) set_message(e, false, "wrapped to the bottom");
    select_match(e, i);
}

static void set_query(Editor *e, const char *text, size_t len) {
    str_clear(&e->query);
    str_append(&e->query, "", 0);
    str_append(&e->query, text, len);
    e->query_cur = e->query.len;
}

/* Ctrl+F: the selection (on one line) or the previous query becomes the query. */
static void find_open(Editor *e) {
    size_t a, b;
    bool sel = sel_range(e, &a, &b);
    if (sel && b - a <= 256 && buffer_line_of(e->buf, a) == buffer_line_of(e->buf, b)) {
        char text[256];
        set_query(e, text, buffer_read(e->buf, a, text, b - a));
    } else {
        set_query(e, e->last_query.data, e->last_query.len);
    }
    e->query_fresh = e->query.len > 0;
    e->finding = true;
    e->find_origin = sel ? a : e->cur;
    if (e->query.len) find_update(e, e->find_origin);
}

/* Close the bar. The current match stays selected, so it can be copied or
 * typed over. (With no match, find_update() already put the cursor back.) */
static void find_close(Editor *e) {
    e->finding = false;
    if (e->query.len) {
        str_clear(&e->last_query);
        str_append(&e->last_query, e->query.data, e->query.len);
    }
    buffer_undo_break(e->buf);
}

/* F3 / Shift+F3 with the bar closed: the next / previous match of the last query. */
static void find_again(Editor *e, bool backward) {
    if (e->last_query.len == 0) {
        set_message(e, false, "Nothing to find yet: press Ctrl+F");
        return;
    }
    set_query(e, e->last_query.data, e->last_query.len);
    size_t a = e->cur, b = e->cur;
    sel_range(e, &a, &b);
    matches_find(&e->matches, e->buf, e->query.data, e->query.len, find_ignore_case(e),
                 e->whole_word);
    size_t n = e->matches.n;
    if (n == 0) {
        set_message(e, true, "No matches for \"%s\"", e->query.data);
        return;
    }
    size_t i = matches_at_or_after(&e->matches, backward ? a : b);
    if (backward)
        i = i == 0 ? n - 1 : i - 1;
    else if (i == n)
        i = 0;
    select_match(e, i);
    set_message(e, false, "%zu of %zu%s", i + 1, n, e->matches.capped ? "+" : "");
    buffer_undo_break(e->buf);
}

/* Edit the query; returns false for keys the bar does not handle (they close
 * it and act on the text as usual, e.g. Ctrl+S). */
static bool handle_find_key(Editor *e, uint32_t key, unsigned mods) {
    bool ctrl = mods & MOD_CTRL, alt = mods & MOD_ALT, shift = mods & MOD_SHIFT;
    Str *q = &e->query;
    bool changed = false;

    if (alt && !ctrl && (key == 'c' || key == 'w')) { /* option toggles */
        if (key == 'c')
            e->match_case = !e->match_case;
        else
            e->whole_word = !e->whole_word;
        find_update(e, e->find_origin);
        return true;
    }
    if (ctrl || alt) {
        if (ctrl && !alt && key == 'f') { /* Ctrl+F again: select the query to retype it */
            e->query_fresh = true;
            return true;
        }
        if (key == KEY_BACKSPACE || (ctrl && key == 'h')) { /* delete a word */
            size_t to = e->query_cur, from = to;
            while (from > 0 && q->data[from - 1] == ' ') from--;
            while (from > 0 && q->data[from - 1] != ' ') from--;
            memmove(q->data + from, q->data + to, q->len - to + 1);
            q->len -= to - from;
            e->query_cur = from;
            e->query_fresh = false;
            find_update(e, e->find_origin);
            return true;
        }
        return false;
    }

    switch (key) {
    case KEY_ESC: find_close(e); return true;
    case KEY_ENTER:
    case KEY_F3: find_step(e, shift); return true;
    case KEY_DOWN: find_step(e, false); return true;
    case KEY_UP: find_step(e, true); return true;
    case KEY_LEFT:
        e->query_cur = layout_prev_boundary(q->data, q->len, e->query_cur);
        e->query_fresh = false;
        return true;
    case KEY_RIGHT:
        e->query_cur = layout_next_boundary(q->data, q->len, e->query_cur);
        e->query_fresh = false;
        return true;
    case KEY_HOME:
        e->query_cur = 0;
        e->query_fresh = false;
        return true;
    case KEY_END:
        e->query_cur = q->len;
        e->query_fresh = false;
        return true;
    case KEY_BACKSPACE:
    case KEY_DELETE: {
        size_t from = e->query_cur, to = e->query_cur;
        if (e->query_fresh) {
            from = 0;
            to = q->len;
        } else if (key == KEY_BACKSPACE) {
            from = layout_prev_boundary(q->data, q->len, e->query_cur);
        } else {
            to = layout_next_boundary(q->data, q->len, e->query_cur);
        }
        memmove(q->data + from, q->data + to, q->len - to + 1);
        q->len -= to - from;
        e->query_cur = from;
        changed = true;
        break;
    }
    default:
        if (key < 0x20 || key >= KEY_SPECIAL || key == 0x7F)
            return false; /* PgDn, F5, ...: close, act */
        if (e->query_fresh) set_query(e, "", 0);
        char u[4];
        size_t n = utf8_encode(key, u);
        Str tail = {};
        str_append(&tail, q->data + e->query_cur, q->len - e->query_cur);
        q->len = e->query_cur;
        str_append(q, u, n);
        str_append(q, tail.data, tail.len);
        e->query_cur += n;
        str_free(&tail);
        changed = true;
        break;
    }
    e->query_fresh = false;
    if (changed) find_update(e, e->find_origin);
    return true;
}

/* Pasting into the bar adds the first line of the text to the query. */
static void find_paste(Editor *e, const char *text, size_t len) {
    size_t n = 0;
    while (n < len && text[n] != '\n' && text[n] != '\r') n++;
    if (e->query_fresh) set_query(e, "", 0);
    Str tail = {};
    str_append(&tail, e->query.data + e->query_cur, e->query.len - e->query_cur);
    e->query.len = e->query_cur;
    str_append(&e->query, text, n);
    str_append(&e->query, tail.data, tail.len);
    e->query_cur += n;
    str_free(&tail);
    e->query_fresh = false;
    find_update(e, e->find_origin);
}

static bool is_movement(uint32_t key) {
    return key == KEY_LEFT || key == KEY_RIGHT || key == KEY_UP || key == KEY_DOWN ||
           key == KEY_PAGE_UP || key == KEY_PAGE_DOWN || key == KEY_HOME || key == KEY_END;
}

static void move_key(Editor *e, uint32_t key, bool ctrl, bool alt) {
    long page = text_rows(e) > 1 ? text_rows(e) - 1 : 1;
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
    default: break;
    }
}

/* Start an edit that replaces the selection: deletion + edit are one undo step. */
static bool begin_replace(Editor *e) {
    size_t a, b;
    if (!sel_range(e, &a, &b)) {
        e->has_sel = false;
        return false;
    }
    buffer_undo_break(e->buf);
    buffer_undo_begin(e->buf);
    delete_selection(e);
    return true;
}

static void end_replace(Editor *e, bool replaced) {
    if (!replaced) return;
    buffer_undo_end(e->buf);
    buffer_undo_break(e->buf);
}

static void handle_key(Editor *e, uint32_t key, unsigned mods) {
    bool ctrl = mods & MOD_CTRL, alt = mods & MOD_ALT, shift = mods & MOD_SHIFT;

    if (key == 'q' && ctrl && !alt) {
        request_quit(e);
        return;
    }
    e->quit_armed = false;

    if (key == KEY_ESC) {
        e->has_sel = false;
        return;
    }
    if (key == KEY_F3) {
        find_again(e, shift);
        return;
    }

    if (ctrl && !alt) {
        switch (key) {
        case 's': save(e); return;
        case 'z': undo(e, shift); return;
        case 'y': undo(e, true); return;
        case 'a':
            select_range(e, 0, buffer_length(e->buf));
            buffer_undo_break(e->buf);
            return;
        case 'c': copy(e, false); return;
        case 'x': copy(e, true); return;
        case 'v': paste(e, e->clip.data, e->clip.len); return;
        case 'f': find_open(e); return;
        case 'h': /* many terminals send Ctrl+Backspace as Ctrl+H */
            before_edit(e);
            if (!delete_selection(e)) erase(e, word_target(e, false), e->cur);
            return;
        default: break;
        }
    }

    if (is_movement(key)) {
        size_t a, b;
        bool had = sel_range(e, &a, &b);
        if (shift) { /* Shift + movement extends the selection */
            if (!e->has_sel) {
                e->anchor = e->cur;
                e->has_sel = true;
            }
        } else {
            e->has_sel = false;
            if (had && !ctrl && !alt && (key == KEY_LEFT || key == KEY_RIGHT)) {
                move_to(e, key == KEY_LEFT ? a : b); /* collapse to the edge */
                buffer_undo_break(e->buf);
                return;
            }
        }
        move_key(e, key, ctrl, alt);
        buffer_undo_break(e->buf); /* typing after a jump is a new undo step */
        return;
    }

    switch (key) {
    case KEY_BACKSPACE:
        before_edit(e);
        if (delete_selection(e)) break;
        if (ctrl || alt)
            erase(e, word_target(e, false), e->cur);
        else
            backspace(e);
        break;
    case KEY_DELETE:
        before_edit(e);
        if (delete_selection(e)) break;
        if (ctrl || alt)
            erase(e, e->cur, word_target(e, true));
        else
            delete_forward(e);
        break;
    case KEY_ENTER: {
        before_edit(e);
        bool r = begin_replace(e);
        newline(e);
        end_replace(e, r);
        break;
    }
    case KEY_TAB: {
        before_edit(e);
        size_t first, last;
        selected_lines(e, &first, &last);
        size_t a, b;
        bool sel = sel_range(e, &a, &b);
        if (shift) {
            if (sel)
                shift_lines(e, true);
            else
                outdent(e);
        } else if (sel && first != last) {
            shift_lines(e, false);
        } else {
            bool r = begin_replace(e);
            indent(e);
            end_replace(e, r);
        }
        break;
    }
    default:
        if (key >= 0x20 && key < KEY_SPECIAL && key != 0x7F &&
            !(mods & (MOD_CTRL | MOD_ALT | MOD_SUPER))) {
            before_edit(e);
            bool r = begin_replace(e);
            type_char(e, key);
            end_replace(e, r);
        }
        break;
    }
}

/* Buffer position under a screen cell of the text area. */
static size_t pos_at(Editor *e, int x, int y) {
    size_t line = e->top + (size_t)(y < 0 ? 0 : y), count = buffer_line_count(e->buf);
    if (line >= count) line = count - 1;
    int col = x - gutter_width(e) + e->left;
    size_t start = load_line(e, line);
    return start + layout_byte_at(e->line.data, e->line.len, col < 0 ? 0 : col, TAB_WIDTH);
}

static void handle_mouse(Editor *e, const InputEvent *ev, bool *follow) {
    if (ev->mouse.button == MOUSE_WHEEL_UP || ev->mouse.button == MOUSE_WHEEL_DOWN) {
        scroll_by(e, ev->mouse.button == MOUSE_WHEEL_UP ? -WHEEL_LINES : WHEEL_LINES);
        *follow = false; /* scrolling the view does not move the cursor */
        return;
    }
    if (ev->mouse.button != MOUSE_LEFT) return;

    if (ev->mouse.action == MOUSE_DRAG) { /* extend the selection; below the text scrolls */
        int y = ev->mouse.y < text_rows(e) ? ev->mouse.y : text_rows(e);
        move_to(e, pos_at(e, ev->mouse.x, y));
        e->has_sel = true;
        return;
    }
    if (ev->mouse.action != MOUSE_PRESS || ev->mouse.y >= text_rows(e)) return;

    size_t pos = pos_at(e, ev->mouse.x, ev->mouse.y);
    long long now = now_ms();
    bool again = pos == e->last_click_pos && now - e->last_click_ms < MULTI_CLICK_MS;
    e->clicks = again ? e->clicks % 3 + 1 : 1;
    e->last_click_ms = now;
    e->last_click_pos = pos;
    buffer_undo_break(e->buf);

    if (ev->mods & MOD_SHIFT) { /* Shift+click extends the selection */
        if (!e->has_sel) {
            e->anchor = e->cur;
            e->has_sel = true;
        }
        move_to(e, pos);
        return;
    }
    size_t line = buffer_line_of(e->buf, pos), start = load_line(e, line);
    if (e->clicks == 2) { /* double click: the word */
        size_t a, b;
        layout_word_bounds(e->line.data, e->line.len, pos - start, &a, &b);
        select_range(e, start + a, start + b);
    } else if (e->clicks == 3) { /* triple click: the line */
        size_t next = line + 1 < buffer_line_count(e->buf) ? buffer_line_start(e->buf, line + 1)
                                                           : buffer_length(e->buf);
        select_range(e, start, next);
    } else {
        move_to(e, pos);
        e->anchor = e->cur; /* a drag from here selects */
        e->has_sel = false;
    }
}

void editor_handle(Editor *e, const InputEvent *ev) {
    bool follow = true;
    switch (ev->type) {
    case EV_KEY:
        e->message[0] = '\0';
        if (e->finding) {
            if (handle_find_key(e, ev->key, ev->mods)) break;
            find_close(e); /* any other command closes the bar and runs as usual */
        }
        handle_key(e, ev->key, ev->mods);
        break;
    case EV_PASTE:
        e->message[0] = '\0';
        e->quit_armed = false;
        if (e->finding)
            find_paste(e, ev->text, ev->text_len);
        else
            paste(e, ev->text, ev->text_len);
        break;
    case EV_MOUSE:
        if (e->finding && ev->mouse.button == MOUSE_LEFT && ev->mouse.action == MOUSE_PRESS)
            find_close(e); /* clicking in the text leaves the bar */
        handle_mouse(e, ev, &follow);
        break;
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

/* Draw a line's visible part, columns [left, left + width), at screen column
 * x0; bytes in [sel_from, sel_to) are highlighted. */
static void draw_line(Editor *e, Screen *s, int row, int x0, int width, size_t line,
                      size_t sel_from, size_t sel_to) {
    size_t start = load_line(e, line), pos = 0;
    const HlSpans *spans = highlighter_line(&e->hl, e->buf, line, e->line.data, e->line.len);
    size_t span = 0;
    const Matches *m = &e->matches;
    size_t k = e->finding ? matches_ending_after(m, start) : m->n; /* matches drawn while finding */
    int col = 0;
    Glyph g;
    int right = e->left + width;
    while (layout_next(e->line.data, e->line.len, &pos, &col, TAB_WIDTH, &g)) {
        while (span < spans->n && spans->v[span].end <= g.start) span++;
        HlClass cls =
            span < spans->n && spans->v[span].start <= g.start ? spans->v[span].cls : HL_NONE;
        if (g.col + g.width <= e->left) continue;
        if (g.col >= right) break;
        size_t at = start + g.start;
        bool selected = at >= sel_from && at < sel_to;
        while (k < m->n && m->pos[k] + m->len <= at) k++;
        bool matched = k < m->n && m->pos[k] <= at;
        Style st = selected ? STYLE_SELECTION : matched ? STYLE_MATCH : STYLE_SYNTAX[cls];
        bool cut = g.col < e->left || g.col + g.width > right; /* a wide glyph cut by an edge */
        if (g.tab || cut) { /* blank cells; only a selection or a match makes them visible */
            if (selected || matched) {
                int from = g.col > e->left ? g.col : e->left;
                int to = g.col + g.width < right ? g.col + g.width : right;
                screen_fill(s, row, x0 + from - e->left, to - from, st);
            }
            continue;
        }
        screen_put(s, row, x0 + g.col - e->left, e->line.data + g.start, g.len, st);
    }
    /* A selected line break shows as one highlighted cell after the text. */
    size_t brk = start + e->line.len;
    if (line + 1 < buffer_line_count(e->buf) && brk >= sel_from && brk < sel_to && col >= e->left &&
        col < right)
        screen_fill(s, row, x0 + col - e->left, 1, STYLE_SELECTION);
}

static int count_chunk_chars(const char *data, size_t len, void *ud) {
    size_t *n = ud;
    for (size_t i = 0; i < len; i++) *n += ((unsigned char)data[i] & 0xC0) != 0x80;
    return 0;
}

/* The find bar replaces the status bar; returns the screen column of its cursor. */
static int draw_find_bar(Editor *e, Screen *s) {
    int row = screen_rows(s) - 1, cols = screen_cols(s);
    screen_fill(s, row, 0, cols, STYLE_STATUS);
    int col = screen_put(s, row, 1, "Find: ", strlen("Find: "), STYLE_STATUS_NAME);
    int qx = col;
    col = screen_put(s, row, col, e->query.data, e->query.len,
                     e->query_fresh ? STYLE_SELECTION : STYLE_STATUS);
    int cursor = qx + layout_col_of(e->query.data, e->query.len, e->query_cur, TAB_WIDTH);

    char info[96] = "";
    bool none = e->query.len > 0 && e->matches.n == 0;
    if (none)
        snprintf(info, sizeof info, "  No matches");
    else if (e->query.len)
        snprintf(info, sizeof info, "  %zu of %zu%s", e->match + 1, e->matches.n,
                 e->matches.capped ? "+" : "");
    col = screen_put(s, row, col, info, strlen(info), none ? STYLE_STATUS_ERROR : STYLE_STATUS);
    if (e->message[0]) {
        char note[192];
        snprintf(note, sizeof note, "  (%s)", e->message);
        col = screen_put(s, row, col, note, strlen(note), STYLE_STATUS);
    }

    /* Right side: option toggles and keys. */
    char opts[160];
    snprintf(opts, sizeof opts,
             " %s Alt+C case  %s Alt+W word   Enter next  Shift+Enter prev  Esc close ",
             e->match_case ? "[x]" : "[ ]", e->whole_word ? "[x]" : "[ ]");
    int opts_len = (int)strlen(opts);
    if (col + 2 + opts_len <= cols)
        screen_put(s, row, cols - opts_len, opts, (size_t)opts_len, STYLE_STATUS_HINT);
    return cursor < cols ? cursor : cols - 1;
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
    char pos[96];
    size_t a, b, chars = 0;
    if (sel_range(e, &a, &b)) buffer_for_each_chunk(e->buf, a, b - a, count_chunk_chars, &chars);
    const char *lang = e->hl.syn ? syntax_name(e->hl.syn) : "";
    const char *gap = e->hl.syn ? "  " : "";
    int n = chars ? snprintf(pos, sizeof pos, "  %s%sLn %zu, Col %d (%zu selected) ", lang, gap,
                             cur_line(e) + 1, col_at(e, e->cur) + 1, chars)
                  : snprintf(pos, sizeof pos, "  %s%sLn %zu, Col %d ", lang, gap, cur_line(e) + 1,
                             col_at(e, e->cur) + 1);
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
    size_t changed;
    if (buffer_take_change(e->buf, &changed))
        highlighter_invalidate(&e->hl, buffer_line_of(e->buf, changed));
    screen_clear(s);
    size_t lines = buffer_line_count(e->buf), current = cur_line(e);
    int number_width = digits(lines), x0 = gutter_width(e), width = text_cols(e);
    size_t sel_from = 0, sel_to = 0;
    sel_range(e, &sel_from, &sel_to);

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
        draw_line(e, s, r, x0, width, line, sel_from, sel_to);
    }
    if (e->finding) {
        int bar_cursor = draw_find_bar(e, s);
        screen_set_cursor(s, screen_rows(s) - 1, bar_cursor, true);
        return;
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

    Str errors = {};
    syntax_init(&errors);
    load_line(e, 0);
    highlighter_init(&e->hl, syntax_find(path, e->line.data, e->line.len));
    if (errors.len) { /* a broken user syntax file: say so, keep working */
        char *nl = strchr(errors.data, '\n');
        if (nl) *nl = '\0';
        set_message(e, true, "Syntax file: %s", errors.data);
    }
    str_free(&errors);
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
    str_free(&e->clip);
    highlighter_free(&e->hl);
    matches_free(&e->matches);
    str_free(&e->query);
    str_free(&e->last_query);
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

bool editor_selection(const Editor *e, size_t *from, size_t *to) {
    return sel_range(e, from, to);
}

bool editor_take_copy(Editor *e, const char **text, size_t *len) {
    if (!e->clip_fresh) return false;
    e->clip_fresh = false;
    *text = e->clip.data;
    *len = e->clip.len;
    return true;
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

        /* Ctrl+V pastes the system clipboard when a local tool can read it. */
        Str sys = {};
        if (ev.type == EV_KEY && ev.key == 'v' && ev.mods == MOD_CTRL && clipboard_paste(&sys) &&
            sys.len > 0)
            ev = (InputEvent){.type = EV_PASTE, .text = sys.data, .text_len = sys.len};
        editor_handle(e, &ev);
        str_free(&sys);

        /* Copied text goes to the system clipboard; OSC 52 leaves with the next frame. */
        const char *copied;
        size_t copied_len;
        if (editor_take_copy(e, &copied, &copied_len)) clipboard_copy(copied, copied_len, &out);
    }

    input_free();
    term_shutdown();
    dump_screen(s);
    str_free(&out);
    screen_free(s);
    editor_free(e);
    return 0;
}
