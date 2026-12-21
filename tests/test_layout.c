#include "test.h"
#include "machina/base.h"
#include "layout.h"

TEST(layout_split_compute_and_collapse) {
    Allocator alloc = heap_allocator();
    int p1 = 1, p2 = 2, p3 = 3;

    LayoutNode *root = layout_new_leaf(alloc, &p1);
    LayoutNode *n1   = root;
    ASSERT_EQ(1, layout_count_leaves(root));

    LayoutNode *n2 = layout_split(alloc, &root, n1, SPLIT_VERT, &p2);
    ASSERT_TRUE(n2 != NULL);
    ASSERT_EQ(2, layout_count_leaves(root));

    LayoutNode *n3 = layout_split(alloc, &root, n2, SPLIT_HORIZ, &p3);
    ASSERT_TRUE(n3 != NULL);
    ASSERT_EQ(3, layout_count_leaves(root));

    Rect full = { 0, 0, 81, 25 };
    layout_compute(root, full);

    /* Left pane: 40x25 at (0,0); divider at x=40; right column: 40x25 at (41,0) */
    ASSERT_EQ(0,  n1->rect.x);
    ASSERT_EQ(40, n1->rect.w);
    ASSERT_EQ(25, n1->rect.h);

    /* Right top: 40x12 at (41,0); divider at y=12; right bottom: 40x12 at (41,13) */
    ASSERT_EQ(41, n2->rect.x);
    ASSERT_EQ(0,  n2->rect.y);
    ASSERT_EQ(40, n2->rect.w);
    ASSERT_EQ(12, n2->rect.h);

    ASSERT_EQ(41, n3->rect.x);
    ASSERT_EQ(13, n3->rect.y);
    ASSERT_EQ(40, n3->rect.w);
    ASSERT_EQ(12, n3->rect.h);

    /* Directional navigation */
    ASSERT_TRUE(layout_find_neighbor(root, n1,  1,  0) == n2 ||
                layout_find_neighbor(root, n1,  1,  0) == n3);
    ASSERT_TRUE(layout_find_neighbor(root, n2, -1,  0) == n1);
    ASSERT_TRUE(layout_find_neighbor(root, n2,  0,  1) == n3);
    ASSERT_TRUE(layout_find_neighbor(root, n3,  0, -1) == n2);
    ASSERT_TRUE(layout_find_neighbor(root, n1, -1,  0) == NULL);

    /* Hit testing */
    ASSERT_TRUE(layout_hit_test(root, 10, 10) == n1);
    ASSERT_TRUE(layout_hit_test(root, 40, 10) == NULL); /* On border */
    ASSERT_TRUE(layout_hit_test(root, 50, 5)  == n2);
    ASSERT_TRUE(layout_hit_test(root, 50, 20) == n3);

    /* Resize n2 right/left -> adjusts parent SPLIT_VERT */
    ASSERT_TRUE(layout_resize_pane(n1, 1, 0, 10));
    layout_compute(root, full);
    ASSERT_EQ(48, n1->rect.w);

    /* Collapse n2 -> n3 replaces parent */
    LayoutNode *next = layout_remove(alloc, &root, n2);
    ASSERT_TRUE(next == n3);
    ASSERT_EQ(2, layout_count_leaves(root));

    /* Collapse n3 -> n1 becomes root again */
    next = layout_remove(alloc, &root, n3);
    ASSERT_TRUE(next == n1);
    ASSERT_TRUE(root == n1);

    /* Collapse final leaf -> root becomes NULL */
    next = layout_remove(alloc, &root, n1);
    ASSERT_TRUE(next == NULL);
    ASSERT_TRUE(root == NULL);
}

int main(void) {
    RUN_TEST(layout_split_compute_and_collapse);
    scratch_release_thread();
    return TEST_SUMMARY();
}
