#include "vt_parser.h"

#include <string.h>

static void vt__clear_seq(VtParser *p) {
    p->nparams     = 0u;
    p->in_subparam = false;
    p->prefix      = 0u;
    p->interm_len  = 0u;
}

static void vt__clear_osc(VtParser *p) {
    p->osc_len      = 0u;
    p->osc_overflow = false;
}

void vt_parser_init(VtParser *p, VtCallbacks cb, void *ctx) {
    if (!p) return;
    memset(p, 0, sizeof(*p));
    p->state = VT_STATE_GROUND;
    p->cb    = cb;
    p->ctx   = ctx;
    utf8_decoder_init(&p->utf8);
}

void vt_parser_reset(VtParser *p) {
    if (!p) return;
    p->state = VT_STATE_GROUND;
    utf8_decoder_init(&p->utf8);
    vt__clear_seq(p);
    vt__clear_osc(p);
}

static void vt__emit_print(VtParser *p, u32 cp) {
    if (p->cb.on_print) p->cb.on_print(p->ctx, cp);
}

static void vt__emit_execute(VtParser *p, u8 c0) {
    if (p->cb.on_execute) p->cb.on_execute(p->ctx, c0);
}

static void vt__emit_esc(VtParser *p, u8 final) {
    if (p->cb.on_esc) p->cb.on_esc(p->ctx, final, p->interm, p->interm_len);
}

static void vt__emit_csi(VtParser *p, u8 final) {
    if (p->cb.on_csi) {
        p->cb.on_csi(p->ctx, final, p->prefix,
                     p->params, p->nparams,
                     p->interm, p->interm_len);
    }
}

static void vt__emit_osc(VtParser *p) {
    if (!p->cb.on_osc || p->osc_overflow) return;
    i32 cmd = -1;
    usize pos = 0u;
    while (pos < p->osc_len && p->osc_buf[pos] >= '0' && p->osc_buf[pos] <= '9') {
        if (cmd < 0) cmd = 0;
        if (cmd < 100000) {
            cmd = cmd * 10 + (i32)(p->osc_buf[pos] - '0');
        }
        pos++;
    }
    if (pos < p->osc_len && p->osc_buf[pos] == ';') {
        pos++;
    }
    Str8 payload = str8(p->osc_buf + pos, p->osc_len - pos);
    p->cb.on_osc(p->ctx, cmd, payload);
}

static void vt__csi_param_digit(VtParser *p, u8 b) {
    if (p->in_subparam) return; /* Ignore colon sub-params cleanly */
    if (p->nparams == 0u) {
        p->params[0] = 0;
        p->nparams   = 1u;
    } else if (p->params[p->nparams - 1u] < 0) {
        p->params[p->nparams - 1u] = 0;
    }
    i32 v = p->params[p->nparams - 1u];
    if (v < 999999) {
        p->params[p->nparams - 1u] = v * 10 + (i32)(b - '0');
    }
}

static void vt__csi_param_sep(VtParser *p) {
    p->in_subparam = false;
    if (p->nparams == 0u) {
        p->params[0] = -1;
        p->params[1] = -1;
        p->nparams   = 2u;
    } else if (p->nparams < VT_MAX_PARAMS) {
        p->params[p->nparams++] = -1;
    }
}

static void vt__feed_ground_byte(VtParser *p, u8 b) {
    /* If inside a multi-byte UTF-8 sequence, decode first */
    if (p->utf8.remaining > 0u) {
        u32 cp = 0u;
        Utf8Status st = utf8_decoder_push(&p->utf8, b, &cp);
        if (st == UTF8_NEED_MORE) return;
        if (st == UTF8_OK || st == UTF8_INVALID) {
            vt__emit_print(p, cp);
            return;
        }
        /* UTF8_INVALID_REPLAY: emit replacement and fall through to process b */
        vt__emit_print(p, cp);
    }

    if (b == 0x1Bu) { /* ESC */
        vt__clear_seq(p);
        p->state = VT_STATE_ESCAPE;
        return;
    }
    if (b < 0x20u) {
        vt__emit_execute(p, b);
        return;
    }
    if (b == 0x7Fu) {
        return; /* Ignore DEL in ground state */
    }
    if (b < 0x80u) {
        vt__emit_print(p, (u32)b);
        return;
    }

    u32 cp = 0u;
    Utf8Status st = utf8_decoder_push(&p->utf8, b, &cp);
    if (st == UTF8_OK || st == UTF8_INVALID) {
        vt__emit_print(p, cp);
    }
}

void vt_parser_feed(VtParser *p, const u8 *data, usize len) {
    if (!p || !data) return;

    for (usize i = 0; i < len; ++i) {
        u8 b = data[i];

        /* Anywhere transitions: CAN (0x18) and SUB (0x1A) abort sequences */
        if (b == 0x18u || b == 0x1Au) {
            utf8_decoder_init(&p->utf8);
            p->state = VT_STATE_GROUND;
            vt__emit_execute(p, b);
            continue;
        }

        /* ESC inside non-ground/non-string states restarts ESC sequence */
        if (b == 0x1Bu &&
            p->state != VT_STATE_GROUND &&
            p->state != VT_STATE_OSC_STRING &&
            p->state != VT_STATE_STRING_IGNORE) {
            utf8_decoder_init(&p->utf8);
            vt__clear_seq(p);
            p->state = VT_STATE_ESCAPE;
            continue;
        }

        switch (p->state) {
            case VT_STATE_GROUND:
                vt__feed_ground_byte(p, b);
                break;

            case VT_STATE_ESCAPE:
                if (b < 0x20u) {
                    vt__emit_execute(p, b);
                } else if (b >= 0x20u && b <= 0x2Fu) {
                    if (p->interm_len < VT_MAX_INTERM) {
                        p->interm[p->interm_len++] = b;
                    }
                    p->state = VT_STATE_ESCAPE_INTERM;
                } else if (b == '[') {
                    vt__clear_seq(p);
                    p->state = VT_STATE_CSI_ENTRY;
                } else if (b == ']') {
                    vt__clear_osc(p);
                    p->state = VT_STATE_OSC_STRING;
                } else if (b == 'P' || b == 'X' || b == '^' || b == '_') {
                    /* DCS / SOS / PM / APC: ignore until ST */
                    p->state = VT_STATE_STRING_IGNORE;
                } else if (b >= 0x30u && b <= 0x7Eu) {
                    vt__emit_esc(p, b);
                    p->state = VT_STATE_GROUND;
                } else if (b == 0x7Fu) {
                    /* Ignore DEL */
                } else {
                    p->state = VT_STATE_GROUND;
                }
                break;

            case VT_STATE_ESCAPE_INTERM:
                if (b < 0x20u) {
                    vt__emit_execute(p, b);
                } else if (b >= 0x20u && b <= 0x2Fu) {
                    if (p->interm_len < VT_MAX_INTERM) {
                        p->interm[p->interm_len++] = b;
                    }
                } else if (b >= 0x30u && b <= 0x7Eu) {
                    vt__emit_esc(p, b);
                    p->state = VT_STATE_GROUND;
                } else if (b != 0x7Fu) {
                    p->state = VT_STATE_GROUND;
                }
                break;

            case VT_STATE_CSI_ENTRY:
                if (b < 0x20u) {
                    vt__emit_execute(p, b);
                } else if (b >= 0x20u && b <= 0x2Fu) {
                    if (p->interm_len < VT_MAX_INTERM) {
                        p->interm[p->interm_len++] = b;
                    }
                    p->state = VT_STATE_CSI_INTERM;
                } else if (b >= '0' && b <= '9') {
                    vt__csi_param_digit(p, b);
                    p->state = VT_STATE_CSI_PARAM;
                } else if (b == ';') {
                    vt__csi_param_sep(p);
                    p->state = VT_STATE_CSI_PARAM;
                } else if (b == ':') {
                    p->in_subparam = true;
                    p->state = VT_STATE_CSI_PARAM;
                } else if (b >= 0x3Cu && b <= 0x3Fu) { /* < = > ? */
                    p->prefix = b;
                    p->state  = VT_STATE_CSI_PARAM;
                } else if (b >= 0x40u && b <= 0x7Eu) {
                    vt__emit_csi(p, b);
                    p->state = VT_STATE_GROUND;
                }
                break;

            case VT_STATE_CSI_PARAM:
                if (b < 0x20u) {
                    vt__emit_execute(p, b);
                } else if (b >= '0' && b <= '9') {
                    vt__csi_param_digit(p, b);
                } else if (b == ';') {
                    vt__csi_param_sep(p);
                } else if (b == ':') {
                    p->in_subparam = true;
                } else if (b >= 0x20u && b <= 0x2Fu) {
                    if (p->interm_len < VT_MAX_INTERM) {
                        p->interm[p->interm_len++] = b;
                    }
                    p->state = VT_STATE_CSI_INTERM;
                } else if (b >= 0x3Cu && b <= 0x3Fu) {
                    p->state = VT_STATE_CSI_IGNORE;
                } else if (b >= 0x40u && b <= 0x7Eu) {
                    vt__emit_csi(p, b);
                    p->state = VT_STATE_GROUND;
                }
                break;

            case VT_STATE_CSI_INTERM:
                if (b < 0x20u) {
                    vt__emit_execute(p, b);
                } else if (b >= 0x20u && b <= 0x2Fu) {
                    if (p->interm_len < VT_MAX_INTERM) {
                        p->interm[p->interm_len++] = b;
                    }
                } else if (b >= 0x30u && b <= 0x3Fu) {
                    p->state = VT_STATE_CSI_IGNORE;
                } else if (b >= 0x40u && b <= 0x7Eu) {
                    vt__emit_csi(p, b);
                    p->state = VT_STATE_GROUND;
                }
                break;

            case VT_STATE_CSI_IGNORE:
                if (b < 0x20u) {
                    vt__emit_execute(p, b);
                } else if (b >= 0x40u && b <= 0x7Eu) {
                    p->state = VT_STATE_GROUND;
                }
                break;

            case VT_STATE_OSC_STRING:
                if (b == 0x07u) { /* BEL terminates OSC */
                    vt__emit_osc(p);
                    p->state = VT_STATE_GROUND;
                } else if (b == 0x1Bu) {
                    p->state = VT_STATE_OSC_ESC;
                } else if (b >= 0x20u || b == '\t') {
                    if (p->osc_len < VT_MAX_OSC_LEN) {
                        p->osc_buf[p->osc_len++] = b;
                    } else {
                        p->osc_overflow = true;
                    }
                }
                break;

            case VT_STATE_OSC_ESC:
                if (b == '\\') { /* ST = ESC \ */
                    vt__emit_osc(p);
                    p->state = VT_STATE_GROUND;
                } else {
                    /* ESC started a new escape sequence */
                    vt__clear_seq(p);
                    p->state = VT_STATE_ESCAPE;
                    /* Re-process this byte in ESCAPE state */
                    i--;
                }
                break;

            case VT_STATE_STRING_IGNORE:
                if (b == 0x1Bu) {
                    p->state = VT_STATE_STRING_ESC;
                }
                break;

            case VT_STATE_STRING_ESC:
                if (b == '\\') {
                    p->state = VT_STATE_GROUND;
                } else if (b != 0x1Bu) {
                    p->state = VT_STATE_STRING_IGNORE;
                }
                break;
        }
    }
}
