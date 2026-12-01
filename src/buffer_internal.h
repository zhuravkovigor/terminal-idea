/* Private to buffer.c and undo.c. */
#ifndef TED_BUFFER_INTERNAL_H
#define TED_BUFFER_INTERNAL_H

#include "buffer.h"

#include <stddef.h>
#include <stdint.h>

enum { SRC_ORIG, SRC_ADD };

/* Append-only byte array with an index of its '\n' offsets. */
typedef struct {
    char *data;
    size_t len, cap;
    size_t *nl; /* sorted offsets of '\n' in data */
    size_t nl_len, nl_cap;
} Source;

/* Treap node = one piece. */
typedef struct Node {
    struct Node *l, *r;
    uint32_t prio;
    unsigned src;                      /* SRC_ORIG or SRC_ADD */
    size_t start, len, lf;             /* the piece: source range and its newline count */
    size_t sub_len, sub_lf, sub_nodes; /* aggregates over the subtree */
} Node;

/*
 * One edit, stored as a swap: the buffer holds cur_len bytes at pos, and
 * `saved` holds the pieces that were there before. Undo and redo are the same
 * operation: cut out [pos, pos+cur_len), splice `saved` in, keep what was cut.
 */
typedef struct {
    size_t pos, cur_len;
    Node *saved;
} Change;

typedef struct {
    Change *ch;
    size_t n, cap;
    bool sealed; /* no more merging into this group */
} UndoGroup;

typedef struct {
    UndoGroup *groups;
    size_t n, cap;
    size_t applied;  /* groups[0..applied) are in effect; the rest can be redone */
    size_t saved_at; /* value of `applied` at the last save; SIZE_MAX = never */
    int depth;       /* nesting of buffer_undo_begin() */
} History;

struct Buffer {
    Source src[2];
    Node *root;
    uint64_t rng;
    History hist;
    size_t changed_from; /* lowest offset edited since buffer_take_change(); SIZE_MAX = none */
    size_t version;      /* incremented by every change */
};

static inline size_t bt_len(const Node *n) {
    return n ? n->sub_len : 0;
}

static inline void note_change(Buffer *b, size_t pos) {
    if (pos < b->changed_from) b->changed_from = pos;
    b->version++;
}

/* Tree primitives (buffer.c). */
Node *bt_merge(Node *a, Node *c);
void bt_split(Buffer *b, Node *t, size_t k, Node **a, Node **c);
void bt_free(Node *n);

/* History hooks (undo.c), called by buffer_insert / buffer_delete. */
void undo_init(Buffer *b);
void undo_free(Buffer *b);
/* After an insert. first = first inserted byte, prev = byte before pos or -1. */
void undo_record_insert(Buffer *b, size_t pos, size_t len, unsigned char first, int prev);
/* After a delete: takes ownership of the removed pieces. */
void undo_record_delete(Buffer *b, size_t pos, Node *removed);

#endif
