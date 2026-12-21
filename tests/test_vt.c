#include "test.h"
#include "machina/base.h"
#include "term.h"
#include "util_buf.h"

#include <string.h>

static void feed_str(Term *t, const char *s) {
    term_feed(t, (const u8 *)s, strlen(s));
}

static void get_row_ascii(const Grid *g, u16 y, char *out, usize out_cap) {
    usize n = OS_MIN((usize)g->cols, out_cap - 1u);
    for (usize x = 0; x < n; ++x) {
        u32 cp = g->lines[y].cells[x].cp;
        out[x] = (cp >= 0x20u && cp < 0x7Fu) ? (char)cp : '?';
    }
    out[n] = '\0';
}

TEST(term_print_wrap_and_scrollback) {
    Term t;
    ASSERT_TRUE(term_init(&t, heap_allocator(), 6, 3, 10));

    feed_str(&t, "abcdef123456\r\nXY\r\nZZ");
    /* Line 0 ("abcdef") scrolled into scrollback; visible rows:
     * 0: "123456" (wrapped=false because explicit \r\n)
     * 1: "XY    "
     * 2: "ZZ    " */
    ASSERT_EQ(1, t.scrollback.count);
    const GridLine *sb = scrollback_get(&t.scrollback, 1);
    ASSERT_TRUE(sb != NULL);
    ASSERT_EQ('a', sb->cells[0].cp);
    ASSERT_EQ('f', sb->cells[5].cp);
    ASSERT_TRUE(sb->wrapped);

    char row[16];
    get_row_ascii(t.active, 0, row, sizeof(row));
    ASSERT_STR_EQ("123456", row);
    get_row_ascii(t.active, 1, row, sizeof(row));
    ASSERT_STR_EQ("XY    ", row);
    get_row_ascii(t.active, 2, row, sizeof(row));
    ASSERT_STR_EQ("ZZ    ", row);

    term_free(&t);
}

TEST(term_sgr_colors_and_attrs) {
    Term t;
    ASSERT_TRUE(term_init(&t, heap_allocator(), 20, 4, 16));

    feed_str(&t, "\x1b[1;3;4:3;38;5;208;48;2;10;20;30mA\x1b[0mB");

    Cell a = t.active->lines[0].cells[0];
    ASSERT_EQ('A', a.cp);
    ASSERT_TRUE((a.attrs & ATTR_BOLD) != 0);
    ASSERT_TRUE((a.attrs & ATTR_ITALIC) != 0);
    ASSERT_TRUE((a.attrs & ATTR_UNDERLINE) != 0);
    ASSERT_EQ(COLOR_INDEXED, a.fg.mode);
    ASSERT_EQ(208, a.fg.r);
    ASSERT_EQ(COLOR_RGB, a.bg.mode);
    ASSERT_EQ(10, a.bg.r);
    ASSERT_EQ(20, a.bg.g);
    ASSERT_EQ(30, a.bg.b);

    Cell b = t.active->lines[0].cells[1];
    ASSERT_EQ('B', b.cp);
    ASSERT_EQ(ATTR_NONE, b.attrs);
    ASSERT_EQ(COLOR_DEFAULT, b.fg.mode);
    ASSERT_EQ(COLOR_DEFAULT, b.bg.mode);

    term_free(&t);
}

TEST(term_scroll_region_and_edit) {
    Term t;
    ASSERT_TRUE(term_init(&t, heap_allocator(), 8, 5, 16));

    feed_str(&t, "HDR     \r\n");
    feed_str(&t, "L1      \r\n");
    feed_str(&t, "L2      \r\n");
    feed_str(&t, "L3      \r\n");
    feed_str(&t, "FTR     ");

    /* Set scroll region to rows 2..4 (1-based) => 0-based [1, 4) */
    feed_str(&t, "\x1b[2;4r\x1b[4;1H\nL4");

    char row[16];
    get_row_ascii(t.active, 0, row, sizeof(row));
    ASSERT_STR_EQ("HDR     ", row);
    get_row_ascii(t.active, 1, row, sizeof(row));
    ASSERT_STR_EQ("L2      ", row);
    get_row_ascii(t.active, 2, row, sizeof(row));
    ASSERT_STR_EQ("L3      ", row);
    get_row_ascii(t.active, 3, row, sizeof(row));
    ASSERT_STR_EQ("L4      ", row);
    get_row_ascii(t.active, 4, row, sizeof(row));
    ASSERT_STR_EQ("FTR     ", row);

    /* ICH / DCH on row 1 ("L2      ") */
    feed_str(&t, "\x1b[2;2H\x1b[2@XX");
    get_row_ascii(t.active, 1, row, sizeof(row));
    ASSERT_STR_EQ("LXX2    ", row);
    feed_str(&t, "\x1b[2;2H\x1b[2P");
    get_row_ascii(t.active, 1, row, sizeof(row));
    ASSERT_STR_EQ("L2      ", row);

    term_free(&t);
}

TEST(term_alt_screen_preserves_primary) {
    Term t;
    ASSERT_TRUE(term_init(&t, heap_allocator(), 10, 4, 16));

    feed_str(&t, "PRIMARY");
    ASSERT_EQ(7, t.cur.x);
    ASSERT_EQ(0, t.cur.y);

    feed_str(&t, "\x1b[?1049h\x1b[2;1HALT_VIEW");
    ASSERT_TRUE(t.using_alt);

    char row[16];
    get_row_ascii(t.active, 0, row, sizeof(row));
    ASSERT_STR_EQ("          ", row);
    get_row_ascii(t.active, 1, row, sizeof(row));
    ASSERT_STR_EQ("ALT_VIEW  ", row);

    feed_str(&t, "\x1b[?1049l");
    ASSERT_FALSE(t.using_alt);
    ASSERT_EQ(7, t.cur.x);
    ASSERT_EQ(0, t.cur.y);
    get_row_ascii(t.active, 0, row, sizeof(row));
    ASSERT_STR_EQ("PRIMARY   ", row);

    term_free(&t);
}

TEST(term_wide_utf8_and_split_chunks) {
    Term t;
    ASSERT_TRUE(term_init(&t, heap_allocator(), 6, 2, 8));

    /* Feed '中' (E4 B8 AD) split one byte at a time */
    const u8 zhong[3] = { 0xE4u, 0xB8u, 0xADu };
    term_feed(&t, &zhong[0], 1);
    term_feed(&t, &zhong[1], 1);
    term_feed(&t, &zhong[2], 1);

    ASSERT_EQ(0x4E2Du, t.active->lines[0].cells[0].cp);
    ASSERT_EQ(2, t.active->lines[0].cells[0].width);
    ASSERT_TRUE((t.active->lines[0].cells[1].attrs & ATTR_WIDE_CONT) != 0);
    ASSERT_EQ(2, t.cur.x);

    /* Overwrite second half of wide char -> clears left half cleanly */
    feed_str(&t, "\x1b[1;2HX");
    ASSERT_EQ(' ', t.active->lines[0].cells[0].cp);
    ASSERT_EQ(1, t.active->lines[0].cells[0].width);
    ASSERT_EQ('X', t.active->lines[0].cells[1].cp);

    term_free(&t);
}

typedef struct HookCapture {
    ByteBuf reply;
    ByteBuf clip;
    int     bells;
} HookCapture;

static void cap_reply(void *ctx, const void *data, usize len) {
    HookCapture *hc = (HookCapture *)ctx;
    bytebuf_push(&hc->reply, data, len);
}

static void cap_clip(void *ctx, Str8 payload) {
    HookCapture *hc = (HookCapture *)ctx;
    bytebuf_push_str(&hc->clip, payload);
}

static void cap_bell(void *ctx) {
    ((HookCapture *)ctx)->bells++;
}

TEST(term_osc_dsr_and_resize) {
    Term t;
    ASSERT_TRUE(term_init(&t, heap_allocator(), 20, 5, 8));

    HookCapture hc;
    bytebuf_init(&hc.reply, heap_allocator());
    bytebuf_init(&hc.clip, heap_allocator());
    hc.bells = 0;

    TermHooks hooks = { cap_reply, cap_clip, cap_bell, &hc };
    term_set_hooks(&t, hooks);

    feed_str(&t, "\x1b]2;spindle-pane\x07\x1b]52;c;aGVsbG8=\x1b\\\x07\x1b[3;5H\x1b[6n");

    ASSERT_TRUE(str8_eq(term_title(&t), str8_lit("spindle-pane")));
    ASSERT_TRUE(str8_eq(bytebuf_str(&hc.clip), str8_lit("c;aGVsbG8=")));
    ASSERT_EQ(1, hc.bells);
    ASSERT_TRUE(str8_eq(bytebuf_str(&hc.reply), str8_lit("\x1b[3;5R")));

    ASSERT_TRUE(term_resize(&t, 4, 2));
    ASSERT_EQ(3, t.cur.x);
    ASSERT_EQ(1, t.cur.y);

    bytebuf_free(&hc.reply);
    bytebuf_free(&hc.clip);
    term_free(&t);
}

TEST(term_cbt_cht_and_throughput_stress) {
    Term t;
    ASSERT_TRUE(term_init(&t, heap_allocator(), 80, 24, 256));

    /* CHT (forward tab) and CBT (backward tab) */
    feed_str(&t, "\x1b[2I"); /* Jump to col 16 */
    ASSERT_EQ(16, t.cur.x);
    feed_str(&t, "\x1b[1Z"); /* Back to col 8 */
    ASSERT_EQ(8, t.cur.x);

    /* Feed 1000 colored lines + interspersed resizes under ASan/UBSan */
    const char *line = "\x1b[38;5;45mSpindle\x1b[0m \x1b[1;38;2;255;120;50mfast\x1b[0m 中🚀\r\n";
    usize llen = strlen(line);
    for (int i = 0; i < 1000; ++i) {
        term_feed(&t, (const u8 *)line, llen);
        if (i == 300) ASSERT_TRUE(term_resize(&t, 40, 12));
        if (i == 600) ASSERT_TRUE(term_resize(&t, 120, 30));
    }
    ASSERT_EQ(256, t.scrollback.count);

    term_free(&t);
}

int main(void) {
    RUN_TEST(term_print_wrap_and_scrollback);
    RUN_TEST(term_sgr_colors_and_attrs);
    RUN_TEST(term_scroll_region_and_edit);
    RUN_TEST(term_alt_screen_preserves_primary);
    RUN_TEST(term_wide_utf8_and_split_chunks);
    RUN_TEST(term_osc_dsr_and_resize);
    RUN_TEST(term_cbt_cht_and_throughput_stress);
    scratch_release_thread();
    return TEST_SUMMARY();
}
