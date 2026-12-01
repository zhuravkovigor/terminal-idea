#include "editor.h"
#include "buffer.h"
#include "input.h"
#include "render.h"
#include "term.h"
#include "util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    TAB_WIDTH = 4,
    LINE_READ_MAX = 8192, /* bytes of one line read for display */
    WHEEL_LINES = 3,
};

static const Style STYLE_TEXT = {};
static const Style STYLE_GUTTER = {.fg = COLOR_IDX(243)};
static const Style STYLE_EMPTY = {.fg = COLOR_IDX(238)};
static const Style STYLE_STATUS = {.fg = COLOR_IDX(253), .bg = COLOR_IDX(237)};
static const Style STYLE_STATUS_NAME = {
    .fg = COLOR_IDX(255), .bg = COLOR_IDX(237), .attrs = ATTR_BOLD};
static const Style STYLE_STATUS_HINT = {.fg = COLOR_IDX(234), .bg = COLOR_IDX(110)};

typedef struct {
    Buffer *buf;
    const char *name; /* shown in the status bar */
    bool is_new;
    size_t top; /* first visible line */
    Screen *screen;
    Str out;
    char *line; /* scratch for reading one line */
    bool quit;
} Editor;

static int text_rows(const Editor *e) {
    int rows = screen_rows(e->screen) - 1; /* last row is the status bar */
    return rows > 0 ? rows : 0;
}

static size_t max_top(const Editor *e) {
    size_t lines = buffer_line_count(e->buf), rows = (size_t)text_rows(e);
    return lines > rows ? lines - rows : 0;
}

static void scroll_by(Editor *e, long delta) {
    if (delta < 0) {
        size_t up = (size_t)-delta;
        e->top = e->top > up ? e->top - up : 0;
    } else {
        e->top += (size_t)delta;
    }
    size_t limit = max_top(e);
    if (e->top > limit) e->top = limit;
}

/* Decimal digits in n: 1..20 (SIZE_MAX has 20). */
static int digits(size_t n) {
    int d = 1;
    while (n >= 10 && d < 20) {
        n /= 10;
        d++;
    }
    return d;
}

/* Draw one buffer line starting at screen column col0, expanding tabs. */
static void draw_line(Editor *e, int row, int col0, size_t line) {
    size_t start = buffer_line_start(e->buf, line);
    size_t n = buffer_line_end(e->buf, line) - start;
    if (n > LINE_READ_MAX) n = LINE_READ_MAX;
    n = buffer_read(e->buf, start, e->line, n);
    if (n > 0 && e->line[n - 1] == '\r') n--; /* CRLF file */

    int cols = screen_cols(e->screen), col = col0;
    size_t i = 0;
    while (i < n && col < cols) {
        size_t j = i;
        while (j < n && e->line[j] != '\t') j++;
        if (j > i) col = screen_put(e->screen, row, col, e->line + i, j - i, STYLE_TEXT);
        if (j < n) { /* tab: advance to the next tab stop */
            col += TAB_WIDTH - (col - col0) % TAB_WIDTH;
            j++;
        }
        i = j;
    }
}

static void draw_status(Editor *e) {
    int row = screen_rows(e->screen) - 1, cols = screen_cols(e->screen);
    size_t lines = buffer_line_count(e->buf);
    size_t last = e->top + (size_t)text_rows(e);
    if (last > lines) last = lines;

    screen_fill(e->screen, row, 0, cols, STYLE_STATUS);
    int col = screen_put(e->screen, row, 1, e->name, strlen(e->name), STYLE_STATUS_NAME);
    char info[96];
    int n = snprintf(info, sizeof info, "  %s%zu lines  ·  read-only preview",
                     e->is_new ? "[new file]  " : "", lines);
    if (n > 0) col = screen_put(e->screen, row, col, info, (size_t)n, STYLE_STATUS);

    /* Right part wins on narrow screens: the left part is cut with an ellipsis. */
    char right[96];
    n = snprintf(right, sizeof right, "  Ln %zu-%zu ", lines ? e->top + 1 : 0, last);
    const char *hint = " Ctrl+Q quit ";
    int hint_len = (int)strlen(hint);
    int right_col = cols - hint_len - (n > 0 ? n : 0);
    if (n > 0 && right_col > 1) {
        if (col > right_col) /* left text runs into the right part */
            screen_put(e->screen, row, right_col - 1, "…", strlen("…"), STYLE_STATUS);
        screen_put(e->screen, row, right_col, right, (size_t)n, STYLE_STATUS);
        screen_put(e->screen, row, cols - hint_len, hint, (size_t)hint_len, STYLE_STATUS_HINT);
    }
}

static void draw(Editor *e) {
    Screen *s = e->screen;
    screen_clear(s);

    size_t lines = buffer_line_count(e->buf);
    int number_width = digits(lines);
    int text_col = number_width + 2; /* " 123 " */
    for (int r = 0; r < text_rows(e); r++) {
        size_t line = e->top + (size_t)r;
        if (line >= lines) {
            screen_put(s, r, number_width, "~", 1, STYLE_EMPTY);
            continue;
        }
        char num[32];
        int width = number_width < 1 ? 1 : number_width > 20 ? 20 : number_width;
        int n = snprintf(num, sizeof num, "%*zu", width, line + 1);
        if (n > 0) screen_put(s, r, 1, num, (size_t)n, STYLE_GUTTER);
        draw_line(e, r, text_col, line);
    }
    draw_status(e);
    screen_set_cursor(s, 0, 0, false);

    screen_render(s, &e->out);
    if (term_write(e->out.data, e->out.len) < 0) e->quit = true;
    str_clear(&e->out);
}

static void handle(Editor *e, const InputEvent *ev) {
    long page = text_rows(e) > 1 ? text_rows(e) - 1 : 1;
    switch (ev->type) {
    case EV_KEY:
        if (ev->key == 'q' && ev->mods == MOD_CTRL) e->quit = true;
        if (ev->key == KEY_UP) scroll_by(e, -1);
        if (ev->key == KEY_DOWN) scroll_by(e, 1);
        if (ev->key == KEY_PAGE_UP) scroll_by(e, -page);
        if (ev->key == KEY_PAGE_DOWN || ev->key == ' ') scroll_by(e, page);
        if (ev->key == KEY_HOME && (ev->mods & MOD_CTRL)) e->top = 0;
        if (ev->key == KEY_END && (ev->mods & MOD_CTRL)) e->top = max_top(e);
        break;
    case EV_MOUSE:
        if (ev->mouse.button == MOUSE_WHEEL_UP) scroll_by(e, -WHEEL_LINES);
        if (ev->mouse.button == MOUSE_WHEEL_DOWN) scroll_by(e, WHEEL_LINES);
        break;
    case EV_RESIZE: {
        int rows, cols;
        term_get_size(&rows, &cols);
        screen_resize(e->screen, rows, cols);
        scroll_by(e, 0); /* re-clamp */
        break;
    }
    case EV_FOCUS:
        if (ev->focused) screen_invalidate(e->screen); /* something may have drawn over us */
        break;
    case EV_PASTE:
    case EV_UNKNOWN:
    case EV_NONE: break;
    }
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

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash && slash[1] ? slash + 1 : path;
}

int editor_run(const char *path) {
    Editor e = {.name = path ? base_name(path) : "[untitled]"};

    e.buf = path ? buffer_load_file(path) : nullptr;
    if (!e.buf) {
        if (path && errno != ENOENT) {
            fprintf(stderr, "ted: %s: %s\n", path, strerror(errno));
            return 1;
        }
        e.buf = buffer_new();
        e.is_new = true;
    }

    if (term_init() < 0) {
        fprintf(stderr, "ted: needs an interactive terminal\n");
        buffer_free(e.buf);
        return 1;
    }
    term_setup(TERM_ALL);
    input_init();

    int rows, cols;
    term_get_size(&rows, &cols);
    e.screen = screen_new(rows, cols);
    e.line = xmalloc(LINE_READ_MAX);

    while (!e.quit) {
        draw(&e);
        InputEvent ev;
        int r = input_read(&ev, -1);
        if (r < 0) break;
        if (r > 0) handle(&e, &ev);
    }

    input_free();
    term_shutdown();
    dump_screen(e.screen);
    free(e.line);
    str_free(&e.out);
    screen_free(e.screen);
    buffer_free(e.buf);
    return 0;
}
