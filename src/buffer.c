#include "buffer_internal.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ------------------------------------------------------------------------ */
/* Sources: append-only byte arrays with an index of their '\n' offsets.    */
/* ------------------------------------------------------------------------ */

static void source_index_newlines(Source *s, size_t from) {
    const char *p = s->data + from, *end = s->data + s->len;
    while (p < end && (p = memchr(p, '\n', (size_t)(end - p))) != nullptr) {
        if (s->nl_len == s->nl_cap) {
            s->nl_cap = s->nl_cap ? s->nl_cap * 2 : 64;
            s->nl = xrealloc(s->nl, s->nl_cap * sizeof *s->nl);
        }
        s->nl[s->nl_len++] = (size_t)(p - s->data);
        p++;
    }
}

/* Append text; returns its start offset in the source. */
static size_t source_append(Source *s, const char *text, size_t n) {
    size_t start = s->len;
    if (s->len + n > s->cap) {
        size_t cap = s->cap ? s->cap : 4096;
        while (cap < s->len + n) cap *= 2;
        s->data = xrealloc(s->data, cap);
        s->cap = cap;
    }
    memcpy(s->data + s->len, text, n);
    s->len += n;
    source_index_newlines(s, start);
    return start;
}

static size_t lower_bound(const size_t *a, size_t n, size_t x) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (a[mid] < x)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/* Newlines in source bytes [start, start+len). O(log n). */
static size_t source_count_lf(const Source *s, size_t start, size_t len) {
    return lower_bound(s->nl, s->nl_len, start + len) - lower_bound(s->nl, s->nl_len, start);
}

/* ------------------------------------------------------------------------ */
/* Treap of pieces                                                           */
/* ------------------------------------------------------------------------ */

static size_t sub_len(const Node *n) {
    return n ? n->sub_len : 0;
}
static size_t sub_lf(const Node *n) {
    return n ? n->sub_lf : 0;
}
static size_t sub_nodes(const Node *n) {
    return n ? n->sub_nodes : 0;
}

static void update(Node *n) {
    n->sub_len = n->len + sub_len(n->l) + sub_len(n->r);
    n->sub_lf = n->lf + sub_lf(n->l) + sub_lf(n->r);
    n->sub_nodes = 1 + sub_nodes(n->l) + sub_nodes(n->r);
}

static uint32_t next_prio(Buffer *b) {
    /* xorshift64*: deterministic, so behaviour is reproducible in tests */
    b->rng ^= b->rng >> 12;
    b->rng ^= b->rng << 25;
    b->rng ^= b->rng >> 27;
    return (uint32_t)((b->rng * 0x2545F4914F6CDD1DULL) >> 32);
}

static Node *node_new(Buffer *b, unsigned src, size_t start, size_t len) {
    Node *n = xmalloc(sizeof *n);
    n->l = n->r = nullptr;
    n->prio = next_prio(b);
    n->src = src;
    n->start = start;
    n->len = len;
    n->lf = source_count_lf(&b->src[src], start, len);
    update(n);
    return n;
}

void bt_free(Node *n) {
    while (n) { /* iterate on the right child to bound recursion */
        bt_free(n->l);
        Node *r = n->r;
        free(n);
        n = r;
    }
}

Node *bt_merge(Node *a, Node *c) {
    if (!a) return c;
    if (!c) return a;
    if (a->prio > c->prio) {
        a->r = bt_merge(a->r, c);
        update(a);
        return a;
    }
    c->l = bt_merge(a, c->l);
    update(c);
    return c;
}

/* Split t into *a = first k bytes and *c = the rest, cutting a piece if needed. */
void bt_split(Buffer *b, Node *t, size_t k, Node **a, Node **c) {
    if (!t) {
        *a = *c = nullptr;
        return;
    }
    size_t ll = sub_len(t->l);
    if (k <= ll) {
        bt_split(b, t->l, k, a, &t->l);
        update(t);
        *c = t;
    } else if (k >= ll + t->len) {
        bt_split(b, t->r, k - ll - t->len, &t->r, c);
        update(t);
        *a = t;
    } else {
        size_t off = k - ll;
        Node *tail = node_new(b, t->src, t->start + off, t->len - off);
        Node *right = t->r;
        t->len = off;
        t->lf = source_count_lf(&b->src[t->src], t->start, off);
        t->r = nullptr;
        update(t);
        *a = t;
        *c = bt_merge(tail, right);
    }
}

/*
 * Typing appends to ADD right after the previous insertion, so the last piece
 * before the cursor can usually just grow instead of adding a new piece.
 */
static int extend_last(Node *t, size_t add_start, size_t n, size_t nlf) {
    if (!t) return 0;
    if (t->r) {
        if (!extend_last(t->r, add_start, n, nlf)) return 0;
        update(t);
        return 1;
    }
    if (t->src != SRC_ADD || t->start + t->len != add_start) return 0;
    t->len += n;
    t->lf += nlf;
    update(t);
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Public API                                                                */
/* ------------------------------------------------------------------------ */

Buffer *buffer_new(void) {
    Buffer *b = xmalloc(sizeof *b);
    memset(b, 0, sizeof *b);
    b->rng = 0x9E3779B97F4A7C15ULL;
    undo_init(b);
    b->changed_from = SIZE_MAX;
    return b;
}

/* Take ownership of data as the ORIGINAL source. */
static void set_original(Buffer *b, char *data, size_t len) {
    Source *s = &b->src[SRC_ORIG];
    s->data = data;
    s->len = s->cap = len;
    source_index_newlines(s, 0);
    if (len) b->root = node_new(b, SRC_ORIG, 0, len);
}

Buffer *buffer_from_mem(const char *data, size_t len) {
    Buffer *b = buffer_new();
    char *copy = xmalloc(len);
    if (len) memcpy(copy, data, len);
    set_original(b, copy, len);
    return b;
}

void buffer_free(Buffer *b) {
    if (!b) return;
    undo_free(b);
    bt_free(b->root);
    for (int i = 0; i < 2; i++) {
        free(b->src[i].data);
        free(b->src[i].nl);
    }
    free(b);
}

size_t buffer_length(const Buffer *b) {
    return sub_len(b->root);
}

size_t buffer_line_count(const Buffer *b) {
    return sub_lf(b->root) + 1;
}

size_t buffer_piece_count(const Buffer *b) {
    return sub_nodes(b->root);
}

void buffer_insert(Buffer *b, size_t pos, const char *text, size_t len) {
    if (len == 0) return;
    size_t total = buffer_length(b);
    if (pos > total) pos = total;

    int prev = -1;
    if (pos > 0) {
        char c;
        buffer_read(b, pos - 1, &c, 1);
        prev = (unsigned char)c;
    }

    Source *add = &b->src[SRC_ADD];
    size_t nl_before = add->nl_len;
    size_t start = source_append(add, text, len);
    size_t nlf = add->nl_len - nl_before;

    Node *left, *right;
    bt_split(b, b->root, pos, &left, &right);
    if (!extend_last(left, start, len, nlf))
        left = bt_merge(left, node_new(b, SRC_ADD, start, len));
    b->root = bt_merge(left, right);
    note_change(b, pos);
    undo_record_insert(b, pos, len, (unsigned char)text[0], prev);
}

void buffer_delete(Buffer *b, size_t pos, size_t len) {
    size_t total = buffer_length(b);
    if (pos >= total || len == 0) return;
    if (len > total - pos) len = total - pos;

    Node *left, *mid, *right;
    bt_split(b, b->root, pos, &left, &mid);
    bt_split(b, mid, len, &mid, &right);
    b->root = bt_merge(left, right);
    note_change(b, pos);
    undo_record_delete(b, pos, mid); /* the history keeps the removed pieces */
}

static int walk(const Buffer *b, const Node *t, size_t base, size_t from, size_t to,
                BufferChunkFn fn, void *ud) {
    while (t && from < to) {
        size_t nstart = base + sub_len(t->l);
        size_t nend = nstart + t->len;
        if (from < nstart) {
            int r = walk(b, t->l, base, from, to, fn, ud);
            if (r) return r;
        }
        if (from < nend && to > nstart) {
            size_t lo = from > nstart ? from : nstart;
            size_t hi = to < nend ? to : nend;
            int r = fn(b->src[t->src].data + t->start + (lo - nstart), hi - lo, ud);
            if (r) return r;
        }
        if (to <= nend) break;
        base = nend; /* continue into the right subtree iteratively */
        t = t->r;
    }
    return 0;
}

int buffer_for_each_chunk(const Buffer *b, size_t pos, size_t len, BufferChunkFn fn, void *ud) {
    size_t total = buffer_length(b);
    if (pos >= total) return 0;
    if (len > total - pos) len = total - pos;
    return walk(b, b->root, 0, pos, pos + len, fn, ud);
}

typedef struct {
    char *out;
    size_t len;
} CopyCtx;

static int copy_chunk(const char *data, size_t len, void *ud) {
    CopyCtx *c = ud;
    memcpy(c->out + c->len, data, len);
    c->len += len;
    return 0;
}

size_t buffer_read(const Buffer *b, size_t pos, char *out, size_t len) {
    CopyCtx c = {out, 0};
    buffer_for_each_chunk(b, pos, len, copy_chunk, &c);
    return c.len;
}

char *buffer_text(const Buffer *b, size_t pos, size_t len) {
    size_t total = buffer_length(b);
    if (pos > total) pos = total;
    if (len > total - pos) len = total - pos;
    char *s = xmalloc(len + 1);
    s[buffer_read(b, pos, s, len)] = '\0';
    return s;
}

/* Offset of the k-th newline (1-based) in the whole buffer; k <= total newlines. */
static size_t nth_newline(const Buffer *b, size_t k) {
    const Node *t = b->root;
    size_t base = 0;
    while (t) {
        size_t llf = sub_lf(t->l);
        if (k <= llf) {
            t = t->l;
            continue;
        }
        k -= llf;
        base += sub_len(t->l);
        if (k <= t->lf) {
            const Source *s = &b->src[t->src];
            size_t first = lower_bound(s->nl, s->nl_len, t->start);
            return base + (s->nl[first + k - 1] - t->start);
        }
        k -= t->lf;
        base += t->len;
        t = t->r;
    }
    return base; /* unreachable for valid k */
}

size_t buffer_line_start(const Buffer *b, size_t line) {
    if (line == 0) return 0;
    if (line > sub_lf(b->root)) return buffer_length(b);
    return nth_newline(b, line) + 1;
}

size_t buffer_line_end(const Buffer *b, size_t line) {
    if (line >= sub_lf(b->root)) return buffer_length(b);
    return nth_newline(b, line + 1);
}

size_t buffer_line_of(const Buffer *b, size_t pos) {
    const Node *t = b->root;
    size_t count = 0;
    while (t) {
        size_t ll = sub_len(t->l);
        if (pos < ll) {
            t = t->l;
            continue;
        }
        count += sub_lf(t->l);
        pos -= ll;
        if (pos <= t->len) return count + source_count_lf(&b->src[t->src], t->start, pos);
        count += t->lf;
        pos -= t->len;
        t = t->r;
    }
    return count;
}

/* ------------------------------------------------------------------------ */
/* Files                                                                     */
/* ------------------------------------------------------------------------ */

Buffer *buffer_load_file(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return nullptr;

    struct stat st;
    if (fstat(fd, &st) < 0) goto fail;
    if (S_ISDIR(st.st_mode)) {
        errno = EISDIR;
        goto fail;
    }

    /* st_size is only a hint: pipes and /proc files report 0. */
    size_t cap = st.st_size > 0 ? (size_t)st.st_size + 1 : 4096, len = 0;
    char *data = xmalloc(cap);
    for (;;) {
        if (len == cap) data = xrealloc(data, cap *= 2);
        ssize_t n = read(fd, data + len, cap - len);
        if (n < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            free(data);
            errno = e;
            goto fail;
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    close(fd);

    Buffer *b = buffer_new();
    set_original(b, data, len);
    return b;

fail: {
    int e = errno;
    close(fd);
    errno = e;
    return nullptr;
}
}

typedef struct {
    int fd;
} WriteCtx;

static int write_chunk(const char *data, size_t len, void *ud) {
    WriteCtx *w = ud;
    while (len > 0) {
        ssize_t n = write(w->fd, data, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        data += n;
        len -= (size_t)n;
    }
    return 0;
}

static void fsync_dir(const char *dir) {
    int fd = open(dir, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    fsync(fd); /* best effort: makes the rename itself durable */
    close(fd);
}

int buffer_save_file(Buffer *b, const char *path) {
    char *target = nullptr, *tmp = nullptr, *dir = nullptr;
    int fd = -1, e;
    struct stat st;

    /* Write through symlinks instead of replacing the link with a file. */
    if (lstat(path, &st) == 0 && S_ISLNK(st.st_mode)) {
        target = realpath(path, nullptr);
        if (!target) return -1;
    } else {
        target = xmalloc(strlen(path) + 1);
        strcpy(target, path);
    }
    int exists = stat(target, &st) == 0;

    const char *slash = strrchr(target, '/');
    const char *base = slash ? slash + 1 : target;
    size_t dir_len = slash ? (size_t)(slash - target) : 0;
    dir = xmalloc(dir_len + 2);
    if (slash) {
        memcpy(dir, target, dir_len ? dir_len : 1); /* "/file" -> "/" */
        dir[dir_len ? dir_len : 1] = '\0';
    } else {
        strcpy(dir, ".");
    }

    /* Temporary file next to the target: same filesystem, so rename is atomic. */
    size_t tmp_size = strlen(dir) + strlen(base) + 16;
    tmp = xmalloc(tmp_size);
    (void)bprintf(tmp, tmp_size, 0, "%s/.%s.ted-XXXXXX", dir, base); /* sized exactly */
    fd = mkstemp(tmp);
    if (fd < 0) goto fail_keep_tmp;

    mode_t mode;
    if (exists) {
        mode = st.st_mode & 07777;
        if (fchown(fd, st.st_uid, st.st_gid) < 0) { /* only root may give files away */
        }
    } else {
        mode_t mask = umask(0);
        umask(mask);
        mode = 0666 & ~mask;
    }
    if (fchmod(fd, mode) < 0) goto fail;

    WriteCtx w = {fd};
    if (buffer_for_each_chunk(b, 0, buffer_length(b), write_chunk, &w)) goto fail;
    if (fsync(fd) < 0) goto fail;
    if (close(fd) < 0) {
        fd = -1;
        goto fail;
    }
    fd = -1;
    if (rename(tmp, target) < 0) goto fail;
    fsync_dir(dir);
    buffer_mark_saved(b);

    free(tmp);
    free(dir);
    free(target);
    return 0;

fail:
    e = errno;
    if (fd >= 0) close(fd);
    unlink(tmp);
    errno = e;
fail_keep_tmp:
    e = errno;
    free(tmp);
    free(dir);
    free(target);
    errno = e;
    return -1;
}

bool buffer_take_change(Buffer *b, size_t *from) {
    if (b->changed_from == SIZE_MAX) return false;
    *from = b->changed_from;
    b->changed_from = SIZE_MAX;
    return true;
}

size_t buffer_version(const Buffer *b) {
    return b->version;
}
