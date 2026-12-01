/*
 * Tests for the screen renderer (src/render.c) and character widths.
 *
 * The renderer's output is fed into a small terminal emulator (below) that
 * applies it the way a real terminal would, including wide-character
 * overwrite rules and the pending-wrap state. After every frame the emulated
 * screen must match the frame that was drawn.
 */
#include "render.h"
#include "utf8.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        checks++;                                                                                  \
        if (!(cond)) {                                                                             \
            failures++;                                                                            \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);               \
        }                                                                                          \
    } while (0)

/* ------------------------------------------------------------------------ */
/* A minimal terminal emulator                                               */
/* ------------------------------------------------------------------------ */

typedef struct {
    char text[64];
    int width;
    Style style;
} VCell;

typedef struct {
    int rows, cols;
    VCell *g;
    int r, c;
    bool pending; /* wrote into the last column: next char wraps first */
    Style st;
    bool cursor_visible;
    int sync_depth;
    int last_r, last_c; /* last cell written, for combining marks */
    bool join;
    char error[160];
} VT;

static VCell *vcell(VT *vt, int r, int c) {
    return &vt->g[r * vt->cols + c];
}

static void vt_blank(VT *vt, int r, int c) {
    *vcell(vt, r, c) = (VCell){.text = " ", .width = 1, .style = {.bg = vt->st.bg}};
}

static void vt_init(VT *vt, int rows, int cols) {
    free(vt->g);
    *vt = (VT){.rows = rows, .cols = cols, .cursor_visible = true, .last_r = -1};
    vt->g = calloc((size_t)(rows * cols), sizeof *vt->g);
    if (!vt->g) abort();
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) vt_blank(vt, r, c);
}

static void vt_fail(VT *vt, const char *msg) {
    if (!vt->error[0]) snprintf(vt->error, sizeof vt->error, "%s", msg);
}

static void vt_sgr(VT *vt, const int *p, int np) {
    if (np == 0) {
        vt->st = (Style){};
        return;
    }
    for (int i = 0; i < np; i++) {
        switch (p[i]) {
        case 0: vt->st = (Style){}; break;
        case 1: vt->st.attrs |= ATTR_BOLD; break;
        case 2: vt->st.attrs |= ATTR_DIM; break;
        case 3: vt->st.attrs |= ATTR_ITALIC; break;
        case 4: vt->st.attrs |= ATTR_UNDERLINE; break;
        case 7: vt->st.attrs |= ATTR_REVERSE; break;
        case 38:
        case 48: {
            uint32_t *dst = p[i] == 38 ? &vt->st.fg : &vt->st.bg;
            if (i + 2 < np && p[i + 1] == 5) {
                *dst = COLOR_IDX(p[i + 2]);
                i += 2;
            } else if (i + 4 < np && p[i + 1] == 2) {
                *dst = COLOR_RGB(p[i + 2], p[i + 3], p[i + 4]);
                i += 4;
            } else {
                vt_fail(vt, "bad extended colour");
            }
            break;
        }
        default: vt_fail(vt, "unsupported SGR parameter");
        }
    }
}

static void vt_print(VT *vt, const char *bytes, size_t n, uint32_t cp) {
    int w = utf8_width(cp);
    if (w == 0 || vt->join) {
        if (vt->last_r >= 0) {
            VCell *c = vcell(vt, vt->last_r, vt->last_c);
            size_t len = strlen(c->text);
            if (len + n < sizeof c->text) {
                memcpy(c->text + len, bytes, n);
                c->text[len + n] = '\0';
            }
        }
        vt->join = cp == 0x200D;
        return;
    }
    if (w < 0) {
        vt_fail(vt, "raw control character in output");
        return;
    }
    if (vt->pending) {
        vt->pending = false;
        vt->c = 0;
        if (++vt->r >= vt->rows) {
            vt_fail(vt, "output scrolled the screen");
            vt->r = vt->rows - 1;
        }
    }
    if (w == 2 && vt->c == vt->cols - 1) {
        vt_fail(vt, "wide character written into the last column");
        return;
    }
    int r = vt->r, c = vt->c;
    VCell *cell = vcell(vt, r, c);
    if (cell->width == 0 && c > 0) vt_blank(vt, r, c - 1);
    if (cell->width == 2 && w == 1 && c + 1 < vt->cols) vt_blank(vt, r, c + 1);
    if (w == 2) {
        VCell *next = vcell(vt, r, c + 1);
        if (next->width == 2 && c + 2 < vt->cols) vt_blank(vt, r, c + 2);
        *next = (VCell){.text = "", .width = 0, .style = vt->st};
    }
    *cell = (VCell){.width = w, .style = vt->st};
    memcpy(cell->text, bytes, n);
    cell->text[n] = '\0';
    vt->last_r = r;
    vt->last_c = c;
    if (c + w >= vt->cols) {
        vt->c = vt->cols - 1;
        vt->pending = true;
    } else {
        vt->c = c + w;
    }
}

static void vt_feed(VT *vt, const char *s, size_t len) {
    size_t i = 0;
    while (i < len && !vt->error[0]) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == 0x1b) {
            if (i + 1 >= len || s[i + 1] != '[') {
                vt_fail(vt, "ESC not followed by [");
                return;
            }
            i += 2;
            char priv = 0;
            if (i < len && s[i] == '?') priv = s[i++];
            int p[16] = {}, np = 0;
            bool any = false;
            while (i < len && ((s[i] >= '0' && s[i] <= '9') || s[i] == ';')) {
                if (s[i] == ';') {
                    if (np < 15) np++;
                } else {
                    p[np] = p[np] * 10 + (s[i] - '0');
                }
                any = true;
                i++;
            }
            if (any) np++;
            if (i >= len) {
                vt_fail(vt, "truncated escape sequence");
                return;
            }
            char fin = s[i++];
            if (priv == '?') {
                if (np == 1 && p[0] == 25 && (fin == 'h' || fin == 'l'))
                    vt->cursor_visible = fin == 'h';
                else if (np == 1 && p[0] == 2026 && fin == 'h')
                    vt->sync_depth++;
                else if (np == 1 && p[0] == 2026 && fin == 'l')
                    vt->sync_depth--;
                else
                    vt_fail(vt, "unsupported private mode");
                continue;
            }
            switch (fin) {
            case 'H':
                vt->r = (np > 0 && p[0] ? p[0] : 1) - 1;
                vt->c = (np > 1 && p[1] ? p[1] : 1) - 1;
                if (vt->r >= vt->rows || vt->c >= vt->cols) vt_fail(vt, "cursor moved off screen");
                vt->pending = false;
                break;
            case 'J':
                if (np != 1 || p[0] != 2) vt_fail(vt, "unsupported ED");
                for (int r = 0; r < vt->rows; r++)
                    for (int c = 0; c < vt->cols; c++) vt_blank(vt, r, c);
                break;
            case 'K':
                if (np > 0 && p[0] != 0) vt_fail(vt, "unsupported EL");
                if (vt->c > 0 && vcell(vt, vt->r, vt->c)->width == 0)
                    vt_blank(vt, vt->r, vt->c - 1);
                for (int c = vt->c; c < vt->cols; c++) vt_blank(vt, vt->r, c);
                vt->pending = false;
                break;
            case 'm': vt_sgr(vt, p, np); break;
            default: vt_fail(vt, "unsupported CSI sequence");
            }
            continue;
        }
        uint32_t cp;
        size_t n = utf8_decode((const unsigned char *)s + i, len - i, &cp);
        if (n == 0) {
            vt_fail(vt, "truncated UTF-8 in output");
            return;
        }
        vt_print(vt, s + i, n, cp);
        i += n;
    }
}

/* Render a frame into the emulator and compare every cell and the cursor. */
static bool frame_ok(Screen *s, VT *vt, Str *out, int cur_r, int cur_c, bool cur_vis) {
    str_clear(out);
    screen_render(s, out);
    vt_feed(vt, out->data, out->len);
    if (vt->error[0]) {
        fprintf(stderr, "  emulator: %s\n", vt->error);
        return false;
    }
    if (vt->sync_depth != 0) {
        fprintf(stderr, "  synchronized update not closed\n");
        return false;
    }
    for (int r = 0; r < vt->rows; r++) {
        for (int c = 0; c < vt->cols; c++) {
            const Cell *want = screen_cell(s, r, c);
            const VCell *got = vcell(vt, r, c);
            if (strcmp(want->text, got->text) != 0 || want->width != got->width ||
                want->style.fg != got->style.fg || want->style.bg != got->style.bg ||
                want->style.attrs != got->style.attrs) {
                fprintf(stderr, "  cell %d,%d: want \"%s\" w%d, got \"%s\" w%d\n", r, c, want->text,
                        want->width, got->text, got->width);
                return false;
            }
        }
    }
    if (vt->r != cur_r || vt->c != cur_c || vt->cursor_visible != cur_vis) {
        fprintf(stderr, "  cursor: want %d,%d %s, got %d,%d %s\n", cur_r, cur_c,
                cur_vis ? "shown" : "hidden", vt->r, vt->c,
                vt->cursor_visible ? "shown" : "hidden");
        return false;
    }
    return true;
}

#define PUT(s, r, c, lit, st) screen_put((s), (r), (c), (lit), sizeof(lit) - 1, (st))

static const Style plain = {};
static const Style red_bold = {.fg = COLOR_IDX(196), .attrs = ATTR_BOLD};
static const Style bar = {.fg = COLOR_RGB(20, 20, 20), .bg = COLOR_RGB(200, 200, 255)};

/* ------------------------------------------------------------------------ */

static void test_width(void) {
    CHECK(utf8_width('a') == 1);
    CHECK(utf8_width(0x44F) == 1);   /* я */
    CHECK(utf8_width(0x6F22) == 2);  /* 漢 */
    CHECK(utf8_width(0xAC00) == 2);  /* 가 */
    CHECK(utf8_width(0xFF21) == 2);  /* fullwidth A */
    CHECK(utf8_width(0x1F600) == 2); /* 😀 */
    CHECK(utf8_width(0x0301) == 0);  /* combining acute */
    CHECK(utf8_width(0x200D) == 0);  /* ZWJ */
    CHECK(utf8_width(0xFE0F) == 0);  /* variation selector */
    CHECK(utf8_width(0x1F3FD) == 0); /* skin tone modifier */
    CHECK(utf8_width(0x00AD) == 0);  /* soft hyphen */
    CHECK(utf8_width('\t') == -1);
    CHECK(utf8_width(0x7F) == -1);
    CHECK(utf8_width(0x9B) == -1);  /* C1 CSI */
    CHECK(utf8_width(0x2192) == 1); /* → */
}

static void test_basic_and_minimal_output(void) {
    Screen *s = screen_new(4, 20);
    VT vt = {};
    vt_init(&vt, 4, 20);
    Str out = {};

    screen_clear(s);
    CHECK(PUT(s, 0, 0, "hello", red_bold) == 5);
    PUT(s, 1, 2, "мир", plain);
    screen_fill(s, 3, 0, 20, bar);
    PUT(s, 3, 1, " status ", bar);
    screen_set_cursor(s, 1, 5, true);
    CHECK(frame_ok(s, &vt, &out, 1, 5, true));

    /* Same frame again: nothing but the frame markers and cursor placement. */
    CHECK(frame_ok(s, &vt, &out, 1, 5, true));
    CHECK(strcmp(out.data, "\x1b[?2026h\x1b[?25l\x1b[2;6H\x1b[?25h\x1b[?2026l") == 0);
    CHECK(strstr(out.data, "hello") == nullptr);

    /* One changed character: a short update containing just that character. */
    PUT(s, 0, 0, "j", red_bold);
    CHECK(frame_ok(s, &vt, &out, 1, 5, true));
    CHECK(strstr(out.data, "j") != nullptr && strstr(out.data, "ello") == nullptr);
    CHECK(out.len < 64);

    /* A shorter line: the rest is erased with one EL. */
    screen_clear(s);
    PUT(s, 0, 0, "hi", plain);
    screen_set_cursor(s, 0, 2, false);
    CHECK(frame_ok(s, &vt, &out, 0, 2, false));
    CHECK(strstr(out.data, "\x1b[K") != nullptr);

    str_free(&out);
    free(vt.g);
    screen_free(s);
}

static void test_wide_and_combining(void) {
    Screen *s = screen_new(3, 10);
    VT vt = {};
    vt_init(&vt, 3, 10);
    Str out = {};

    screen_clear(s);
    CHECK(PUT(s, 0, 0, "漢字", plain) == 4);
    CHECK(screen_cell(s, 0, 0)->width == 2 && screen_cell(s, 0, 1)->width == 0);
    CHECK(frame_ok(s, &vt, &out, 0, 0, false));

    /* Overwrite the right half of 漢: its left half becomes a blank. */
    PUT(s, 0, 1, "x", plain);
    CHECK(strcmp(screen_cell(s, 0, 0)->text, " ") == 0);
    CHECK(strcmp(screen_cell(s, 0, 1)->text, "x") == 0);
    CHECK(frame_ok(s, &vt, &out, 0, 0, false));

    /* A wide character that does not fit at the right edge becomes a space. */
    CHECK(PUT(s, 1, 8, "a漢", plain) == 10);
    CHECK(strcmp(screen_cell(s, 1, 9)->text, " ") == 0);
    CHECK(PUT(s, 1, 0, "0123456789abc", plain) == 10); /* clipped */

    /* Combining marks and ZWJ sequences stay in one cell. */
    CHECK(PUT(s, 2, 0, "e\xcc\x81!", plain) == 2);
    CHECK(strcmp(screen_cell(s, 2, 0)->text, "e\xcc\x81") == 0);
    CHECK(PUT(s, 2, 3, "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9", plain) ==
          5); /* 👨‍👩 */
    CHECK(screen_cell(s, 2, 3)->width == 2);

    /* Control characters are shown as '?'. */
    PUT(s, 2, 7, "\t", plain);
    CHECK(strcmp(screen_cell(s, 2, 7)->text, "?") == 0);
    CHECK(frame_ok(s, &vt, &out, 0, 0, false));

    /* Text dump: wide characters once, trailing blanks trimmed. */
    Str dump = {};
    screen_dump(s, &dump);
    CHECK(
        strcmp(dump.data,
               " x字\n0123456789\ne\xcc\x81! \xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9  ?\n") ==
        0);
    str_free(&dump);

    str_free(&out);
    free(vt.g);
    screen_free(s);
}

/* ---- Randomised frames -------------------------------------------------- */

static uint64_t rng = 0xBADC0FFEE0DDF00DULL;
static size_t rnd(size_t n) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return n ? (size_t)(rng % n) : 0;
}

static void test_random_frames(void) {
    static const char *const pieces[] = {
        "a",
        "Z",
        " ",
        "  ",
        "я",
        "ж",
        "漢",
        "字",
        "😀",
        "e\xcc\x81",
        "\t",
        "→",
        "\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd", /* 👍🏽 */
    };
    static const Style styles[] = {
        {},
        {.fg = COLOR_IDX(2)},
        {.bg = COLOR_IDX(236)},
        {.attrs = ATTR_REVERSE},
        {.fg = COLOR_RGB(255, 128, 0), .bg = COLOR_RGB(0, 0, 40), .attrs = ATTR_UNDERLINE},
    };
    int rows = 8, cols = 24;
    Screen *s = screen_new(rows, cols);
    VT vt = {};
    vt_init(&vt, rows, cols);
    Str out = {};
    bool ok = true;

    for (int frame = 0; frame < 2000 && ok; frame++) {
        if (rnd(50) == 0) { /* resize: the next frame is a full repaint */
            rows = 3 + (int)rnd(10);
            cols = 5 + (int)rnd(30);
            screen_resize(s, rows, cols);
            vt_init(&vt, rows, cols);
        }
        if (rnd(4) == 0) screen_clear(s);
        int ops = 1 + (int)rnd(12);
        for (int k = 0; k < ops; k++) {
            int r = (int)rnd((size_t)rows), c = (int)rnd((size_t)cols);
            Style st = styles[rnd(sizeof styles / sizeof styles[0])];
            if (rnd(6) == 0) {
                screen_fill(s, r, c, (int)rnd((size_t)cols), st);
                continue;
            }
            char text[64] = "";
            size_t len = 0;
            for (int n = 1 + (int)rnd(6); n > 0; n--) {
                const char *p = pieces[rnd(sizeof pieces / sizeof pieces[0])];
                size_t pl = strlen(p);
                if (len + pl >= sizeof text) break;
                memcpy(text + len, p, pl);
                len += pl;
            }
            screen_put(s, r, c, text, len, st);
        }
        int cr = (int)rnd((size_t)rows), cc = (int)rnd((size_t)cols);
        bool vis = rnd(2);
        screen_set_cursor(s, cr, cc, vis);
        if (!frame_ok(s, &vt, &out, cr, cc, vis)) {
            fprintf(stderr, "  random frame %d (%dx%d) differs\n", frame, rows, cols);
            ok = false;
        }
    }
    CHECK(ok);
    str_free(&out);
    free(vt.g);
    screen_free(s);
}

int main(void) {
    test_width();
    test_basic_and_minimal_output();
    test_wide_and_combining();
    test_random_frames();

    printf("test_render: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
