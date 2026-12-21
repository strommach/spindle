/*
 * vt_parser.h - Paul Williams VT500-based ANSI/xterm escape sequence parser
 * with integrated streaming UTF-8 decoding.
 */
#ifndef SPINDLE_VT_PARSER_H
#define SPINDLE_VT_PARSER_H

#include "machina/base.h"
#include "utf8.h"

#define VT_MAX_PARAMS  16u
#define VT_MAX_INTERM  4u
#define VT_MAX_OSC_LEN 4096u

typedef enum VtState {
    VT_STATE_GROUND = 0,
    VT_STATE_ESCAPE,
    VT_STATE_ESCAPE_INTERM,
    VT_STATE_CSI_ENTRY,
    VT_STATE_CSI_PARAM,
    VT_STATE_CSI_INTERM,
    VT_STATE_CSI_IGNORE,
    VT_STATE_OSC_STRING,
    VT_STATE_OSC_ESC,
    VT_STATE_STRING_IGNORE,
    VT_STATE_STRING_ESC
} VtState;

typedef struct VtCallbacks {
    void (*on_print)(void *ctx, u32 cp);
    void (*on_execute)(void *ctx, u8 c0);
    void (*on_esc)(void *ctx, u8 final, const u8 *interm, usize interm_len);
    void (*on_csi)(void *ctx, u8 final, u8 prefix,
                   const i32 *params, usize nparams,
                   const u8 *interm, usize interm_len);
    void (*on_osc)(void *ctx, i32 cmd, Str8 payload);
} VtCallbacks;

typedef struct VtParser {
    VtState     state;
    Utf8Decoder utf8;
    VtCallbacks cb;
    void       *ctx;

    i32   params[VT_MAX_PARAMS];
    usize nparams;
    bool  in_subparam;
    u8    prefix;
    u8    interm[VT_MAX_INTERM];
    usize interm_len;

    u8    osc_buf[VT_MAX_OSC_LEN];
    usize osc_len;
    bool  osc_overflow;
} VtParser;

void vt_parser_init(VtParser *p, VtCallbacks cb, void *ctx);
void vt_parser_reset(VtParser *p);
void vt_parser_feed(VtParser *p, const u8 *data, usize len);

OS_STATIC_INLINE i32 vt_param(const i32 *params, usize nparams, usize idx, i32 def) {
    if (idx >= nparams || params[idx] < 0) return def;
    return params[idx];
}

#endif /* SPINDLE_VT_PARSER_H */
