/*
 * input.h - Raw key input decoder, prefix state machine, and action dispatch.
 */
#ifndef SPINDLE_INPUT_H
#define SPINDLE_INPUT_H

#include "machina/base.h"

typedef enum MuxAction {
    ACT_NONE = 0,
    ACT_SEND_PREFIX,
    ACT_DETACH,
    ACT_SPLIT_VERT,
    ACT_SPLIT_HORIZ,
    ACT_CLOSE_PANE,
    ACT_ZOOM_PANE,
    ACT_FOCUS_LEFT,
    ACT_FOCUS_DOWN,
    ACT_FOCUS_UP,
    ACT_FOCUS_RIGHT,
    ACT_RESIZE_LEFT,
    ACT_RESIZE_DOWN,
    ACT_RESIZE_UP,
    ACT_RESIZE_RIGHT,
    ACT_WIN_NEW,
    ACT_WIN_NEXT,
    ACT_WIN_PREV,
    ACT_WIN_CLOSE,
    ACT_WIN_SELECT_0,
    ACT_WIN_SELECT_1,
    ACT_WIN_SELECT_2,
    ACT_WIN_SELECT_3,
    ACT_WIN_SELECT_4,
    ACT_WIN_SELECT_5,
    ACT_WIN_SELECT_6,
    ACT_WIN_SELECT_7,
    ACT_WIN_SELECT_8,
    ACT_WIN_SELECT_9,
    ACT_COPY_MODE,
    ACT_PASTE,
    ACT_REDRAW
} MuxAction;

typedef struct KeyBinding {
    u8        key;
    MuxAction action;
} KeyBinding;

typedef struct InputCallbacks {
    void (*on_action)(void *ctx, MuxAction action);
    void (*on_passthrough)(void *ctx, const u8 *data, usize len);
    void (*on_mouse)(void *ctx, u8 btn, u16 x, u16 y, bool pressed);
    void *ctx;
} InputCallbacks;

typedef struct InputState {
    bool           prefix_armed;
    u8             esc_buf[32];
    usize          esc_len;
    u64            esc_start_ns;
    InputCallbacks cb;
} InputState;

void input_init(InputState *in, InputCallbacks cb);
void input_feed(InputState *in, const u8 *data, usize len, u64 now_ns);

/* Flushes a lone buffered ESC if SPINDLE_ESC_TIMEOUT_MS has elapsed.
 * Returns remaining ms until timeout, or -1 if no ESC is pending. */
int  input_tick(InputState *in, u64 now_ns);

#endif /* SPINDLE_INPUT_H */
