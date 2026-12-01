#include "search.h"
#include "utf8.h"

#include <stdlib.h>
#include <string.h>

/* Upper -> lower for the scripts we fold; 0 if cp is not an upper-case letter.
 * Both sides of every pair have the same UTF-8 length. */
static uint32_t lower_of(uint32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) return cp + 32;    /* Latin-1, not × */
    if (cp >= 0x391 && cp <= 0x3A9 && cp != 0x3A2) return cp + 32; /* Greek */
    if (cp >= 0x410 && cp <= 0x42F) return cp + 32;                /* Cyrillic А-Я */
    if (cp >= 0x400 && cp <= 0x40F) return cp + 80;                /* Ѐ-Џ, Ё */
    return 0;
}

void search_fold(char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) {
            if (c >= 'A' && c <= 'Z') s[i] = (char)(c + 32);
            i++;
            continue;
        }
        uint32_t cp;
        size_t k = utf8_decode((const unsigned char *)s + i, n - i, &cp);
        if (k == 0) break;
        uint32_t lo = lower_of(cp);
        if (lo && k == 2) {
            char u[4];
            if (utf8_encode(lo, u) == 2) memcpy(s + i, u, 2);
        }
        i += k;
    }
}

bool search_has_upper(const char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        uint32_t cp;
        size_t k = utf8_decode((const unsigned char *)s + i, n - i, &cp);
        if (k == 0) break;
        if (lower_of(cp)) return true;
        i += k;
    }
    return false;
}

static bool word_byte(unsigned char c) {
    return c == '_' || c >= 0x80 || (c >= '0' && c <= '9') ||
           ((c | 0x20) >= 'a' && (c | 0x20) <= 'z');
}

static int append_chunk(const char *data, size_t len, void *ud) {
    str_append(ud, data, len);
    return 0;
}

static void push(Matches *m, size_t pos) {
    if (m->n == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 64;
        m->pos = xrealloc(m->pos, m->cap * sizeof *m->pos);
    }
    m->pos[m->n++] = pos;
}

void matches_find(Matches *m, const Buffer *b, const char *needle, size_t n, bool ignore_case,
                  bool whole_word) {
    m->n = 0;
    m->capped = false;
    m->len = n;
    if (n == 0) return;

    /* Typing a query searches again and again in the same text: copy (and
     * case-fold) it only when it changed. */
    if (!m->text.data || m->snap_of != b || m->snap_version != buffer_version(b) ||
        m->snap_folded != ignore_case) {
        str_clear(&m->text);
        str_append(&m->text, "", 0);
        buffer_for_each_chunk(b, 0, buffer_length(b), append_chunk, &m->text);
        if (ignore_case) search_fold(m->text.data, m->text.len);
        m->snap_of = b;
        m->snap_version = buffer_version(b);
        m->snap_folded = ignore_case;
    }
    char *q = xmalloc(n);
    memcpy(q, needle, n);
    if (ignore_case) search_fold(q, n);

    const char *t = m->text.data;
    size_t len = m->text.len;
    for (size_t i = 0; i + n <= len;) {
        const char *hit = memchr(t + i, q[0], len - n + 1 - i);
        if (!hit) break;
        i = (size_t)(hit - t);
        if (memcmp(t + i, q, n) == 0) {
            bool ok = !whole_word || ((i == 0 || !word_byte((unsigned char)t[i - 1])) &&
                                      (i + n == len || !word_byte((unsigned char)t[i + n])));
            if (ok) {
                if (m->n == SEARCH_MAX_MATCHES) {
                    m->capped = true;
                    break;
                }
                push(m, i);
                i += n; /* matches do not overlap */
                continue;
            }
        }
        i++;
    }
    free(q);
}

void matches_free(Matches *m) {
    str_free(&m->text);
    free(m->pos);
    *m = (Matches){};
}

size_t matches_at_or_after(const Matches *m, size_t from) {
    size_t lo = 0, hi = m->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (m->pos[mid] < from)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

size_t matches_ending_after(const Matches *m, size_t from) {
    size_t lo = 0, hi = m->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (m->pos[mid] + m->len <= from)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}
