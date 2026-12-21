/*
 * layout.h - Binary Space Partitioning (BSP) pane layout tree.
 */
#ifndef SPINDLE_LAYOUT_H
#define SPINDLE_LAYOUT_H

#include "machina/base.h"

typedef struct Rect {
    u16 x;
    u16 y;
    u16 w;
    u16 h;
} Rect;

typedef enum SplitDir {
    SPLIT_NONE  = 0, /* Leaf node owning a pane                        */
    SPLIT_VERT  = 1, /* Side-by-side (left | right), vertical divider  */
    SPLIT_HORIZ = 2  /* Stacked (top / bottom), horizontal divider     */
} SplitDir;

typedef struct LayoutNode {
    SplitDir           split;
    u16                ratio_pct; /* Percentage for `first` child (10..90) */
    Rect               rect;
    struct LayoutNode *parent;
    struct LayoutNode *first;
    struct LayoutNode *second;
    void              *pane;      /* Non-NULL iff split == SPLIT_NONE */
} LayoutNode;

LayoutNode *layout_new_leaf(Allocator alloc, void *pane);
void        layout_free_tree(Allocator alloc, LayoutNode *root);

/* Splits `leaf` into two panes along `dir`. Returns the newly created leaf. */
LayoutNode *layout_split(Allocator alloc, LayoutNode **root,
                         LayoutNode *leaf, SplitDir dir, void *new_pane);

/* Removes `leaf` and collapses its parent with its sibling.
 * Returns a replacement leaf to focus, or NULL if the tree is now empty. */
LayoutNode *layout_remove(Allocator alloc, LayoutNode **root, LayoutNode *leaf);

/* Recursively computes geometry for all nodes inside `bounds`. */
void        layout_compute(LayoutNode *node, Rect bounds);

/* Finds nearest leaf in direction (dx, dy) where dx/dy in {-1, 0, 1}. */
LayoutNode *layout_find_neighbor(LayoutNode *root, LayoutNode *cur, int dx, int dy);

/* Returns the leaf containing (x, y), or NULL if on a border/outside. */
LayoutNode *layout_hit_test(LayoutNode *node, u16 x, u16 y);

/* Resizes nearest split ancestor along (dx, dy) by step_pct. */
bool        layout_resize_pane(LayoutNode *leaf, int dx, int dy, u16 step_pct);

LayoutNode *layout_first_leaf(LayoutNode *node);
usize       layout_count_leaves(const LayoutNode *node);

#endif /* SPINDLE_LAYOUT_H */
