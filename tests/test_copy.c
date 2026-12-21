#include "test.h"
#include "machina/base.h"
#include "copy.h"
#include "session.h"

#include <string.h>

static void send_keys(MuxState *mux, Pane *p, const char *keys) {
    copy_handle_input(mux, p, (const u8 *)keys, strlen(keys));
}

TEST(copy_mode_scroll_select_yank_and_search) {
    Allocator alloc = heap_allocator();
    MuxState mux;
    mux_init(&mux, alloc);

    /* Create a lightweight synthetic Pane without spawning a shell */
    Session sess;
    memset(&sess, 0, sizeof(sess));
    sess.mux  = &mux;
    sess.cols = 20;
    sess.rows = 5;

    Window win;
    memset(&win, 0, sizeof(win));
    win.session = &sess;

    Pane pane;
    memset(&pane, 0, sizeof(pane));
    pane.window        = &win;
    pane.pty.master_fd = -1;
    ASSERT_TRUE(term_init(&pane.term, alloc, 20, 4, 20));

    const char *text =
        "alpha needle one\r\n"
        "bravo two\r\n"
        "charlie three\r\n"
        "delta four\r\n"
        "echo five\r\n"
        "foxtrot six";
    term_feed(&pane.term, (const u8 *)text, strlen(text));
    ASSERT_EQ(2, pane.term.scrollback.count);

    /* Enter copy mode and jump to top of scrollback ('g') */
    copy_enter(&pane);
    ASSERT_TRUE(pane.copy.active);
    send_keys(&mux, &pane, "g");
    ASSERT_EQ(2, pane.copy.scroll_offset);
    ASSERT_EQ(0, pane.copy.cur_y);
    ASSERT_EQ(0, pane.copy.cur_x);

    /* Visually select "alpha" (5 chars: x=0..4) and yank */
    send_keys(&mux, &pane, "vlllly");
    ASSERT_FALSE(pane.copy.active);
    ASSERT_TRUE(str8_eq(bytebuf_str(&mux.paste_buf), str8_lit("alpha")));
    /* Base64("alpha") == "YWxwaGE=" -> OSC 52 emitted */
    ASSERT_TRUE(str8_eq(bytebuf_str(&mux.pending_osc52), str8_lit("\x1b]52;c;YWxwaGE=\x1b\\")));

    /* Enter copy mode from bottom and search backwards for "needle" */
    copy_enter(&pane);
    send_keys(&mux, &pane, "G/needle\r");
    ASSERT_TRUE(pane.copy.active);
    ASSERT_EQ(2, pane.copy.scroll_offset);
    ASSERT_EQ(0, pane.copy.cur_y);
    ASSERT_EQ(6, pane.copy.cur_x); /* "alpha needle" -> 'n' at col 6 */

    /* Line visual yank ('Vy') */
    send_keys(&mux, &pane, "Vy");
    ASSERT_FALSE(pane.copy.active);
    ASSERT_TRUE(str8_eq(bytebuf_str(&mux.paste_buf), str8_lit("alpha needle one")));

    term_free(&pane.term);
    mux_free(&mux);
}

int main(void) {
    RUN_TEST(copy_mode_scroll_select_yank_and_search);
    scratch_release_thread();
    return TEST_SUMMARY();
}
