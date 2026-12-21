#include "test.h"
#include "machina/base.h"
#include "render.h"
#include "term.h"

#include <string.h>

TEST(render_diff_emits_zero_bytes_when_unchanged) {
    Screen s;
    ASSERT_TRUE(screen_init(&s, heap_allocator(), 20, 5));

    ByteBuf out;
    bytebuf_init(&out, heap_allocator());

    screen_clear_back(&s, color_default());
    screen_put_text(&s, 0, 0, 20, str8_lit("Hello"), color_default(), color_default(), ATTR_NONE);
    screen_set_cursor(&s, 5, 0, true, 0);
    screen_flush(&s, &out);

    ASSERT_TRUE(out.len > 0u);
    ASSERT_TRUE(str8_starts_with(bytebuf_str(&out), str8_lit("\x1b[?2026h")));
    ASSERT_TRUE(str8_ends_with(bytebuf_str(&out), str8_lit("\x1b[?2026l")));

    /* Second identical flush emits zero bytes */
    bytebuf_clear(&out);
    screen_flush(&s, &out);
    ASSERT_EQ(0, out.len);

    /* Modify a single cell -> emits only minimal diff */
    screen_put_text(&s, 4, 0, 1, str8_lit("!"), color_indexed(1), color_default(), ATTR_BOLD);
    screen_flush(&s, &out);
    Str8 diff = bytebuf_str(&out);
    ASSERT_TRUE(diff.len > 0u && diff.len < 80u);
    ASSERT_TRUE(str8_find(diff, str8_lit("\x1b[1;5H")) >= 0);
    ASSERT_TRUE(str8_find(diff, str8_lit("!")) >= 0);

    bytebuf_free(&out);
    screen_free(&s);
}

TEST(render_blit_term_and_scrollback) {
    Term t;
    ASSERT_TRUE(term_init(&t, heap_allocator(), 10, 3, 10));
    const char *seq = "LINE1\r\nLINE2\r\nLINE3\r\nLINE4";
    term_feed(&t, (const u8 *)seq, strlen(seq));
    /* Scrollback has LINE1; active grid has LINE2, LINE3, LINE4 */

    Screen s;
    ASSERT_TRUE(screen_init(&s, heap_allocator(), 10, 3));
    screen_blit_term(&s, &t, 0, 0, 10, 3, 1); /* Scrolled back 1 line */

    ASSERT_EQ('L', s.back[0].cp);
    ASSERT_EQ('1', s.back[4].cp);
    ASSERT_EQ('2', s.back[10 + 4].cp);
    ASSERT_EQ('3', s.back[20 + 4].cp);

    /* Verify roundtrip by feeding rendered bytes into a second verifier Term */
    ByteBuf out;
    bytebuf_init(&out, heap_allocator());
    screen_set_cursor(&s, 0, 0, true, 0);
    screen_flush(&s, &out);

    Term verify;
    ASSERT_TRUE(term_init(&verify, heap_allocator(), 10, 3, 0));
    term_feed(&verify, out.data, out.len);
    ASSERT_EQ('1', verify.active->lines[0].cells[4].cp);
    ASSERT_EQ('2', verify.active->lines[1].cells[4].cp);
    ASSERT_EQ('3', verify.active->lines[2].cells[4].cp);

    term_free(&verify);
    bytebuf_free(&out);
    screen_free(&s);
    term_free(&t);
}

int main(void) {
    RUN_TEST(render_diff_emits_zero_bytes_when_unchanged);
    RUN_TEST(render_blit_term_and_scrollback);
    scratch_release_thread();
    return TEST_SUMMARY();
}
