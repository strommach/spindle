#include "test.h"
#include "machina/base.h"
#include "config.h"
#include "input.h"
#include "util_buf.h"

typedef struct InputCapture {
    MuxAction actions[16];
    usize     action_count;
    ByteBuf   passed;
    u16       click_x;
    u16       click_y;
    int       clicks;
} InputCapture;

static void cap_action(void *ctx, MuxAction act) {
    InputCapture *ic = (InputCapture *)ctx;
    if (ic->action_count < 16u) ic->actions[ic->action_count++] = act;
}

static void cap_pass(void *ctx, const u8 *data, usize len) {
    InputCapture *ic = (InputCapture *)ctx;
    bytebuf_push(&ic->passed, data, len);
}

static void cap_mouse(void *ctx, u8 btn, u16 x, u16 y, bool pressed) {
    InputCapture *ic = (InputCapture *)ctx;
    if (pressed && btn == 0u) {
        ic->click_x = x;
        ic->click_y = y;
        ic->clicks++;
    }
}

TEST(input_prefix_actions_and_passthrough) {
    InputCapture ic;
    memset(&ic, 0, sizeof(ic));
    bytebuf_init(&ic.passed, heap_allocator());

    InputState in;
    InputCallbacks cb = { cap_action, cap_pass, cap_mouse, &ic };
    input_init(&in, cb);

    /* Plain typing passes straight through */
    const u8 hello[] = "hi";
    input_feed(&in, hello, 2, 1000);
    ASSERT_TRUE(str8_eq(bytebuf_str(&ic.passed), str8_lit("hi")));
    ASSERT_EQ(0, ic.action_count);

    /* Prefix + % -> vertical split; Prefix + Prefix -> send literal prefix */
    const u8 seq[] = { SPINDLE_PREFIX_KEY, '%', SPINDLE_PREFIX_KEY, SPINDLE_PREFIX_KEY };
    input_feed(&in, seq, sizeof(seq), 2000);
    ASSERT_EQ(2, ic.action_count);
    ASSERT_EQ(ACT_SPLIT_VERT, ic.actions[0]);
    ASSERT_EQ(ACT_SEND_PREFIX, ic.actions[1]);

    /* Prefix + Right Arrow (ESC [ C) -> focus right */
    const u8 arrow[] = { SPINDLE_PREFIX_KEY, 0x1Bu, '[', 'C' };
    input_feed(&in, arrow, sizeof(arrow), 3000);
    ASSERT_EQ(3, ic.action_count);
    ASSERT_EQ(ACT_FOCUS_RIGHT, ic.actions[2]);

    bytebuf_free(&ic.passed);
}

TEST(input_esc_timeout_and_sgr_mouse) {
    InputCapture ic;
    memset(&ic, 0, sizeof(ic));
    bytebuf_init(&ic.passed, heap_allocator());

    InputState in;
    InputCallbacks cb = { cap_action, cap_pass, cap_mouse, &ic };
    input_init(&in, cb);

    /* Lone ESC waits until SPINDLE_ESC_TIMEOUT_MS */
    u8 esc = 0x1Bu;
    input_feed(&in, &esc, 1, 100000000ULL);
    ASSERT_EQ(0, ic.passed.len);
    ASSERT_TRUE(input_tick(&in, 105000000ULL) > 0);
    ASSERT_EQ(0, ic.passed.len);
    ASSERT_EQ(-1, input_tick(&in, 100000000ULL + (u64)SPINDLE_ESC_TIMEOUT_MS * 1000000ULL));
    ASSERT_EQ(1, ic.passed.len);
    ASSERT_EQ(0x1Bu, ic.passed.data[0]);

    /* SGR left-click at (15, 7) (1-based 16;8) is intercepted, not raw-leaked */
    const char *click = "\x1b[<0;16;8M";
    usize before = ic.passed.len;
    input_feed(&in, (const u8 *)click, strlen(click), 200000000ULL);
    ASSERT_EQ(1, ic.clicks);
    ASSERT_EQ(15, ic.click_x);
    ASSERT_EQ(7, ic.click_y);
    ASSERT_EQ(before, ic.passed.len);

    bytebuf_free(&ic.passed);
}

int main(void) {
    RUN_TEST(input_prefix_actions_and_passthrough);
    RUN_TEST(input_esc_timeout_and_sgr_mouse);
    scratch_release_thread();
    return TEST_SUMMARY();
}
