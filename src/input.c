#include "input.h"
#include "config.h"

#include <string.h>

/* Compile-time keybinding table (customizable in config.h) */
static const KeyBinding input__bindings[] = SPINDLE_KEYBINDINGS;

void input_init(InputState *in, InputCallbacks cb) {
    if (!in) return;
    memset(in, 0, sizeof(*in));
    in->cb = cb;
}

static void input__passthrough(InputState *in, const u8 *data, usize len) {
    if (in->cb.on_passthrough && len > 0u) {
        in->cb.on_passthrough(in->cb.ctx, data, len);
    }
}

static void input__action(InputState *in, MuxAction act) {
    if (in->cb.on_action && act != ACT_NONE) {
        in->cb.on_action(in->cb.ctx, act);
    }
}

static MuxAction input__lookup_key(u8 key) {
    if (key == (u8)SPINDLE_PREFIX_KEY) {
        return ACT_SEND_PREFIX;
    }
    for (usize i = 0; i < OS_ARRAY_COUNT(input__bindings); ++i) {
        if (input__bindings[i].key == key) {
            return input__bindings[i].action;
        }
    }
    return ACT_NONE;
}

static bool input__try_parse_sgr_mouse(const u8 *buf, usize len, u8 *btn_out, u16 *x_out, u16 *y_out, u8 *final_out) {
    /* Expect: ESC [ < Pb ; Px ; Py (M|m) */
    if (len < 7u || buf[0] != 0x1Bu || buf[1] != '[' || buf[2] != '<') return false;
    u8 fin = buf[len - 1u];
    if (fin != 'M' && fin != 'm') return false;

    u32 vals[3] = { 0, 0, 0 };
    usize part = 0u;
    for (usize i = 3u; i < len - 1u; ++i) {
        u8 c = buf[i];
        if (c == ';') {
            part++;
            if (part >= 3u) return false;
        } else if (c >= '0' && c <= '9') {
            vals[part] = vals[part] * 10u + (u32)(c - '0');
        } else {
            return false;
        }
    }
    if (part != 2u) return false;
    if (btn_out)   *btn_out   = (u8)vals[0];
    if (x_out)     *x_out     = (vals[1] > 0u) ? (u16)(vals[1] - 1u) : 0u;
    if (y_out)     *y_out     = (vals[2] > 0u) ? (u16)(vals[2] - 1u) : 0u;
    if (final_out) *final_out = fin;
    return true;
}

static void input__flush_esc(InputState *in) {
    if (in->esc_len == 0u) return;
    if (in->prefix_armed) {
        /* ESC after prefix cancels prefix mode */
        in->prefix_armed = false;
    } else {
        input__passthrough(in, in->esc_buf, in->esc_len);
    }
    in->esc_len = 0u;
}

static void input__dispatch_csi(InputState *in) {
    /* Handle prefix + arrow keys */
    if (in->prefix_armed) {
        in->prefix_armed = false;
        if (in->esc_len == 3u && in->esc_buf[1] == '[') {
            switch (in->esc_buf[2]) {
                case 'A': input__action(in, ACT_FOCUS_UP);    break;
                case 'B': input__action(in, ACT_FOCUS_DOWN);  break;
                case 'C': input__action(in, ACT_FOCUS_RIGHT); break;
                case 'D': input__action(in, ACT_FOCUS_LEFT);  break;
                default: break;
            }
        }
        in->esc_len = 0u;
        return;
    }

#if SPINDLE_ENABLE_MOUSE
    u8 btn = 0, fin = 0;
    u16 mx = 0, my = 0;
    if (input__try_parse_sgr_mouse(in->esc_buf, in->esc_len, &btn, &mx, &my, &fin)) {
        if (in->cb.on_mouse) {
            in->cb.on_mouse(in->cb.ctx, btn, mx, my, fin == 'M');
        }
        in->esc_len = 0u;
        return;
    }
#endif
    input__passthrough(in, in->esc_buf, in->esc_len);
    in->esc_len = 0u;
}

void input_feed(InputState *in, const u8 *data, usize len, u64 now_ns) {
    if (!in || !data) return;

    for (usize i = 0; i < len; ++i) {
        u8 b = data[i];

        /* Inside an escape sequence? */
        if (in->esc_len > 0u) {
            if (in->esc_len == 1u) {
                if (b == '[' || b == 'O') {
                    in->esc_buf[in->esc_len++] = b;
                    continue;
                }
                /* Not CSI/SS3: flush buffered ESC and re-process byte */
                input__flush_esc(in);
            } else {
                if (in->esc_len < sizeof(in->esc_buf)) {
                    in->esc_buf[in->esc_len++] = b;
                }
                /* SS3 completes on 3rd byte; CSI completes on 0x40..0x7E */
                if ((in->esc_buf[1] == 'O' && in->esc_len == 3u) ||
                    (in->esc_buf[1] == '[' && b >= 0x40u && b <= 0x7Eu) ||
                    in->esc_len >= sizeof(in->esc_buf)) {
                    input__dispatch_csi(in);
                }
                continue;
            }
        }

        if (b == 0x1Bu) {
            in->esc_buf[0]   = b;
            in->esc_len      = 1u;
            in->esc_start_ns = now_ns;
            continue;
        }

        if (in->prefix_armed) {
            in->prefix_armed = false;
            MuxAction act = input__lookup_key(b);
            if (act != ACT_NONE) {
                input__action(in, act);
            }
            continue;
        }

        if (b == (u8)SPINDLE_PREFIX_KEY) {
            in->prefix_armed = true;
            continue;
        }

        input__passthrough(in, &b, 1u);
    }
}

int input_tick(InputState *in, u64 now_ns) {
    if (!in || in->esc_len == 0u) return -1;
    u64 limit_ns = (u64)SPINDLE_ESC_TIMEOUT_MS * 1000000ULL;
    if (now_ns >= in->esc_start_ns + limit_ns) {
        input__flush_esc(in);
        return -1;
    }
    u64 rem_ns = (in->esc_start_ns + limit_ns) - now_ns;
    return (int)(rem_ns / 1000000ULL) + 1;
}
