#include "layout.h"
#include "config.h"

LayoutNode *layout_new_leaf(Allocator alloc, void *pane) {
    LayoutNode *n = alloc_new(alloc, LayoutNode);
    if (!n) return NULL;
    n->split     = SPLIT_NONE;
    n->ratio_pct = 50u;
    n->pane      = pane;
    return n;
}

void layout_free_tree(Allocator alloc, LayoutNode *root) {
    if (!root) return;
    if (root->split != SPLIT_NONE) {
        layout_free_tree(alloc, root->first);
        layout_free_tree(alloc, root->second);
    }
    alloc_delete(alloc, LayoutNode, root);
}

LayoutNode *layout_first_leaf(LayoutNode *node) {
    while (node && node->split != SPLIT_NONE) {
        node = node->first;
    }
    return node;
}

usize layout_count_leaves(const LayoutNode *node) {
    if (!node) return 0u;
    if (node->split == SPLIT_NONE) return 1u;
    return layout_count_leaves(node->first) + layout_count_leaves(node->second);
}

LayoutNode *layout_split(Allocator alloc, LayoutNode **root,
                         LayoutNode *leaf, SplitDir dir, void *new_pane) {
    if (!root || !leaf || leaf->split != SPLIT_NONE || dir == SPLIT_NONE) {
        return NULL;
    }

    LayoutNode *parent = alloc_new(alloc, LayoutNode);
    LayoutNode *added  = layout_new_leaf(alloc, new_pane);
    if (!parent || !added) {
        if (parent) alloc_delete(alloc, LayoutNode, parent);
        if (added)  alloc_delete(alloc, LayoutNode, added);
        return NULL;
    }

    parent->split     = dir;
    parent->ratio_pct = 50u;
    parent->rect      = leaf->rect;
    parent->parent    = leaf->parent;
    parent->first     = leaf;
    parent->second    = added;

    if (leaf->parent) {
        if (leaf->parent->first == leaf) leaf->parent->first = parent;
        else                             leaf->parent->second = parent;
    } else {
        *root = parent;
    }

    leaf->parent  = parent;
    added->parent = parent;
    return added;
}

LayoutNode *layout_remove(Allocator alloc, LayoutNode **root, LayoutNode *leaf) {
    if (!root || !leaf || leaf->split != SPLIT_NONE) return NULL;

    LayoutNode *parent = leaf->parent;
    if (!parent) {
        /* Last remaining leaf in the tree */
        alloc_delete(alloc, LayoutNode, leaf);
        *root = NULL;
        return NULL;
    }

    LayoutNode *sibling = (parent->first == leaf) ? parent->second : parent->first;
    LayoutNode *grand   = parent->parent;

    sibling->parent = grand;
    if (grand) {
        if (grand->first == parent) grand->first = sibling;
        else                        grand->second = sibling;
    } else {
        *root = sibling;
    }

    alloc_delete(alloc, LayoutNode, leaf);
    alloc_delete(alloc, LayoutNode, parent);
    return layout_first_leaf(sibling);
}

void layout_compute(LayoutNode *node, Rect bounds) {
    if (!node) return;
    node->rect = bounds;
    if (node->split == SPLIT_NONE) return;

    if (node->split == SPLIT_VERT) {
        if (bounds.w <= 2u) {
            Rect r = bounds;
            layout_compute(node->first, r);
            layout_compute(node->second, r);
            return;
        }
        u16 avail = (u16)(bounds.w - 1u); /* 1 column for vertical border */
        u16 w1 = (u16)((u32)avail * (u32)node->ratio_pct / 100u);
        u16 min_w = (u16)OS_MIN((u32)SPINDLE_MIN_PANE_COLS, (u32)(avail / 2u));
        if (min_w < 1u) min_w = 1u;
        if (w1 < min_w) w1 = min_w;
        if (avail - w1 < min_w) w1 = (u16)(avail - min_w);
        u16 w2 = (u16)(avail - w1);

        Rect r1 = { bounds.x, bounds.y, w1, bounds.h };
        Rect r2 = { (u16)(bounds.x + w1 + 1u), bounds.y, w2, bounds.h };
        layout_compute(node->first, r1);
        layout_compute(node->second, r2);
    } else { /* SPLIT_HORIZ */
        if (bounds.h <= 2u) {
            Rect r = bounds;
            layout_compute(node->first, r);
            layout_compute(node->second, r);
            return;
        }
        u16 avail = (u16)(bounds.h - 1u); /* 1 row for horizontal border */
        u16 h1 = (u16)((u32)avail * (u32)node->ratio_pct / 100u);
        u16 min_h = (u16)OS_MIN((u32)SPINDLE_MIN_PANE_ROWS, (u32)(avail / 2u));
        if (min_h < 1u) min_h = 1u;
        if (h1 < min_h) h1 = min_h;
        if (avail - h1 < min_h) h1 = (u16)(avail - min_h);
        u16 h2 = (u16)(avail - h1);

        Rect r1 = { bounds.x, bounds.y, bounds.w, h1 };
        Rect r2 = { bounds.x, (u16)(bounds.y + h1 + 1u), bounds.w, h2 };
        layout_compute(node->first, r1);
        layout_compute(node->second, r2);
    }
}

typedef struct NeighborSearch {
    LayoutNode *cur;
    int         dx;
    int         dy;
    LayoutNode *best;
    i32         best_score;
} NeighborSearch;

static void layout__search_neighbor(LayoutNode *node, NeighborSearch *s) {
    if (!node) return;
    if (node->split != SPLIT_NONE) {
        layout__search_neighbor(node->first, s);
        layout__search_neighbor(node->second, s);
        return;
    }
    if (node == s->cur) return;

    Rect a = s->cur->rect;
    Rect b = node->rect;

    i32 primary = -1;
    i32 overlap = 0;

    if (s->dx > 0) {
        if ((i32)b.x >= (i32)(a.x + a.w)) {
            primary = (i32)b.x - (i32)(a.x + a.w);
            i32 lo = OS_MAX((i32)a.y, (i32)b.y);
            i32 hi = OS_MIN((i32)(a.y + a.h), (i32)(b.y + b.h));
            overlap = hi - lo;
        }
    } else if (s->dx < 0) {
        if ((i32)(b.x + b.w) <= (i32)a.x) {
            primary = (i32)a.x - (i32)(b.x + b.w);
            i32 lo = OS_MAX((i32)a.y, (i32)b.y);
            i32 hi = OS_MIN((i32)(a.y + a.h), (i32)(b.y + b.h));
            overlap = hi - lo;
        }
    } else if (s->dy > 0) {
        if ((i32)b.y >= (i32)(a.y + a.h)) {
            primary = (i32)b.y - (i32)(a.y + a.h);
            i32 lo = OS_MAX((i32)a.x, (i32)b.x);
            i32 hi = OS_MIN((i32)(a.x + a.w), (i32)(b.x + b.w));
            overlap = hi - lo;
        }
    } else if (s->dy < 0) {
        if ((i32)(b.y + b.h) <= (i32)a.y) {
            primary = (i32)a.y - (i32)(b.y + b.h);
            i32 lo = OS_MAX((i32)a.x, (i32)b.x);
            i32 hi = OS_MIN((i32)(a.x + a.w), (i32)(b.x + b.w));
            overlap = hi - lo;
        }
    }

    if (primary < 0 || overlap <= 0) return;

    /* Prefer directly adjacent pane, tie-break by center proximity */
    i32 acx = (i32)a.x * 2 + (i32)a.w;
    i32 acy = (i32)a.y * 2 + (i32)a.h;
    i32 bcx = (i32)b.x * 2 + (i32)b.w;
    i32 bcy = (i32)b.y * 2 + (i32)b.h;
    i32 cross = (s->dx != 0) ? (acy > bcy ? acy - bcy : bcy - acy)
                             : (acx > bcx ? acx - bcx : bcx - acx);
    i32 score = primary * 1000 + cross;

    if (!s->best || score < s->best_score) {
        s->best       = node;
        s->best_score = score;
    }
}

LayoutNode *layout_find_neighbor(LayoutNode *root, LayoutNode *cur, int dx, int dy) {
    if (!root || !cur || (dx == 0 && dy == 0)) return NULL;
    NeighborSearch s = { cur, dx, dy, NULL, 0 };
    layout__search_neighbor(root, &s);
    return s.best;
}

LayoutNode *layout_hit_test(LayoutNode *node, u16 x, u16 y) {
    if (!node) return NULL;
    Rect r = node->rect;
    if (x < r.x || x >= r.x + r.w || y < r.y || y >= r.y + r.h) {
        return NULL;
    }
    if (node->split == SPLIT_NONE) return node;
    LayoutNode *hit = layout_hit_test(node->first, x, y);
    if (hit) return hit;
    return layout_hit_test(node->second, x, y);
}

bool layout_resize_pane(LayoutNode *leaf, int dx, int dy, u16 step_pct) {
    if (!leaf || (dx == 0 && dy == 0)) return false;
    SplitDir want = (dx != 0) ? SPLIT_VERT : SPLIT_HORIZ;
    int delta = (dx != 0) ? dx : dy;

    /* Walk up to find the nearest ancestor split along the requested axis */
    LayoutNode *cur = leaf;
    while (cur->parent) {
        LayoutNode *p = cur->parent;
        if (p->split == want) {
            i32 next = (i32)p->ratio_pct + (delta > 0 ? (i32)step_pct : -(i32)step_pct);
            next = OS_CLAMP(next, 10, 90);
            if ((u16)next == p->ratio_pct) return false;
            p->ratio_pct = (u16)next;
            return true;
        }
        cur = p;
    }
    return false;
}
