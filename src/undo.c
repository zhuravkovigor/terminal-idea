/*
 * Undo history for Buffer.
 *
 * Each change is a swap (see Change in buffer_internal.h): undoing it puts the
 * old pieces back and keeps the new ones, redoing swaps again. Because sources
 * are append-only, no text is ever copied: a deleted paragraph costs a few
 * tree nodes in the history, not its size in bytes.
 */
#include "buffer_internal.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

void undo_init(Buffer *b) {
    memset(&b->hist, 0, sizeof b->hist);
    b->hist.saved_at = 0; /* a fresh or just-loaded buffer is unmodified */
}

static void group_free(UndoGroup *g) {
    for (size_t i = 0; i < g->n; i++) bt_free(g->ch[i].saved);
    free(g->ch);
    memset(g, 0, sizeof *g);
}

void undo_free(Buffer *b) {
    History *h = &b->hist;
    for (size_t i = 0; i < h->n; i++) group_free(&h->groups[i]);
    free(h->groups);
    memset(h, 0, sizeof *h);
}

static void seal_last(History *h) {
    if (h->n > 0) h->groups[h->n - 1].sealed = true;
}

/* A new edit makes the undone groups unreachable. */
static void discard_redo(History *h) {
    for (size_t i = h->applied; i < h->n; i++) group_free(&h->groups[i]);
    h->n = h->applied;
    if (h->saved_at > h->applied) h->saved_at = SIZE_MAX; /* saved state is gone */
}

/* The change new edits may merge into, or nullptr. */
static Change *mergeable_change(History *h) {
    if (h->n == 0 || h->applied != h->n) return nullptr;
    UndoGroup *g = &h->groups[h->n - 1];
    if (g->sealed || g->n == 0) return nullptr;
    return &g->ch[g->n - 1];
}

static void push_change(History *h, size_t pos, size_t cur_len, Node *saved) {
    if (h->depth == 0) seal_last(h); /* outside begin/end every change starts a step */

    if (h->n == 0 || h->groups[h->n - 1].sealed) {
        if (h->n == h->cap) {
            h->cap = h->cap ? h->cap * 2 : 64;
            h->groups = xrealloc(h->groups, h->cap * sizeof *h->groups);
        }
        memset(&h->groups[h->n], 0, sizeof h->groups[h->n]);
        h->n++;
        h->applied = h->n;
    }

    UndoGroup *g = &h->groups[h->n - 1];
    if (g->n == g->cap) {
        g->cap = g->cap ? g->cap * 2 : 4;
        g->ch = xrealloc(g->ch, g->cap * sizeof *g->ch);
    }
    g->ch[g->n++] = (Change){.pos = pos, .cur_len = cur_len, .saved = saved};
}

static bool is_space(int c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

void undo_record_insert(Buffer *b, size_t pos, size_t len, unsigned char first, int prev) {
    History *h = &b->hist;
    discard_redo(h);

    Change *c = mergeable_change(h);
    if (c && c->saved == nullptr && c->pos + c->cur_len == pos) {
        /* Typing continues where it left off. Start a new step at a word
         * boundary (space after a word) or after a newline. */
        bool boundary = prev == '\n' || (is_space(first) && prev >= 0 && !is_space(prev));
        if (!boundary || h->depth > 0) {
            c->cur_len += len;
            return;
        }
    }
    push_change(h, pos, len, nullptr);
}

void undo_record_delete(Buffer *b, size_t pos, Node *removed) {
    History *h = &b->hist;
    discard_redo(h);

    size_t n = bt_len(removed);
    Change *c = mergeable_change(h);
    if (c && c->cur_len == 0 && c->saved) {
        if (pos + n == c->pos) { /* Backspace: removed text is before the previous */
            c->saved = bt_merge(removed, c->saved);
            c->pos = pos;
            return;
        }
        if (pos == c->pos) { /* Delete: removed text is after the previous */
            c->saved = bt_merge(c->saved, removed);
            return;
        }
    }
    push_change(h, pos, 0, removed);
}

/* Apply a change in either direction. Returns the end of the text now in place. */
static size_t change_swap(Buffer *b, Change *c) {
    note_change(b, c->pos);
    Node *left, *mid, *right;
    bt_split(b, b->root, c->pos, &left, &mid);
    bt_split(b, mid, c->cur_len, &mid, &right);
    size_t new_len = bt_len(c->saved);
    b->root = bt_merge(bt_merge(left, c->saved), right);
    c->saved = mid;
    c->cur_len = new_len;
    return c->pos + new_len;
}

bool buffer_undo(Buffer *b, size_t *cursor) {
    History *h = &b->hist;
    if (h->applied == 0) return false;
    UndoGroup *g = &h->groups[--h->applied];
    g->sealed = true;
    size_t at = 0;
    for (size_t i = g->n; i-- > 0;) at = change_swap(b, &g->ch[i]);
    if (cursor) *cursor = at;
    return true;
}

bool buffer_redo(Buffer *b, size_t *cursor) {
    History *h = &b->hist;
    if (h->applied == h->n) return false;
    UndoGroup *g = &h->groups[h->applied++];
    g->sealed = true;
    size_t at = 0;
    for (size_t i = 0; i < g->n; i++) at = change_swap(b, &g->ch[i]);
    if (cursor) *cursor = at;
    return true;
}

bool buffer_can_undo(const Buffer *b) {
    return b->hist.applied > 0;
}

bool buffer_can_redo(const Buffer *b) {
    return b->hist.applied < b->hist.n;
}

void buffer_undo_break(Buffer *b) {
    seal_last(&b->hist);
}

void buffer_undo_begin(Buffer *b) {
    if (b->hist.depth++ == 0) seal_last(&b->hist);
}

void buffer_undo_end(Buffer *b) {
    if (b->hist.depth > 0 && --b->hist.depth == 0) seal_last(&b->hist);
}

bool buffer_is_modified(const Buffer *b) {
    return b->hist.applied != b->hist.saved_at;
}

void buffer_mark_saved(Buffer *b) {
    seal_last(&b->hist); /* typing after a save must start a new step */
    b->hist.saved_at = b->hist.applied;
}
