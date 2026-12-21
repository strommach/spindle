#include "term.h"
#include "utf8.h"

#include <stdio.h>
#include <string.h>

static void term__reset_tabstops(Term *t) {
    if (!t->tabstops) return;
    memset(t->tabstops, 0, t->cols);
    for (u16 x = 8u; x < t->cols; x = (u16)(x + 8u)) {
        t->tabstops[x] = 1u;
    }
}

static void term__reset_cursor(TermCursor *c) {
    c->x               = 0u;
    c->y               = 0u;
    c->fg              = color_default();
    c->bg              = color_default();
    c->attrs           = ATTR_NONE;
    c->pending_wrap    = false;
    c->visible         = true;
    c->style           = 0u;
    c->origin          = false;
    c->g0_dec_graphics = false;
}

static u32 term__map_dec_graphics(u32 cp) {
    switch (cp) {
        case '`': return 0x25C6u; /* ◆ */
        case 'a': return 0x2592u; /* ▒ */
        case 'f': return 0x00B0u; /* ° */
        case 'g': return 0x00B1u; /* ± */
        case 'j': return 0x2518u; /* ┘ */
        case 'k': return 0x2510u; /* ┐ */
        case 'l': return 0x250Cu; /* ┌ */
        case 'm': return 0x2514u; /* └ */
        case 'n': return 0x253Cu; /* ┼ */
        case 'q': return 0x2500u; /* ─ */
        case 't': return 0x251Cu; /* ├ */
        case 'u': return 0x2524u; /* ┤ */
        case 'v': return 0x2534u; /* ┴ */
        case 'w': return 0x252Cu; /* ┬ */
        case 'x': return 0x2502u; /* │ */
        case 'y': return 0x2264u; /* ≤ */
        case 'z': return 0x2265u; /* ≥ */
        case '{': return 0x03C0u; /* π */
        case '|': return 0x2260u; /* ≠ */
        case '}': return 0x00A3u; /* £ */
        case '~': return 0x00B7u; /* · */
        default:  return cp;
    }
}

static void term__reply(Term *t, const void *data, usize len) {
    if (t->hooks.on_reply) {
        t->hooks.on_reply(t->hooks.ctx, data, len);
    }
}

static void term__linefeed(Term *t) {
    t->cur.pending_wrap = false;
    if (t->cur.y + 1u == t->scroll_bot) {
        grid_scroll_up(t->active, t->scroll_top, t->scroll_bot, 1u, t->cur.bg);
    } else if (t->cur.y + 1u < t->rows) {
        t->cur.y++;
    }
}

static void term__reverse_index(Term *t) {
    t->cur.pending_wrap = false;
    if (t->cur.y == t->scroll_top) {
        grid_scroll_down(t->active, t->scroll_top, t->scroll_bot, 1u, t->cur.bg);
    } else if (t->cur.y > 0u) {
        t->cur.y--;
    }
}

static void term__put_codepoint(Term *t, u32 cp) {
    if (t->cur.g0_dec_graphics && cp >= 0x5Fu && cp <= 0x7Eu) {
        cp = term__map_dec_graphics(cp);
    }

    i32 w = utf8_wcwidth(cp);
    if (w < 0) return;
    if (w == 0) {
        /* Combining / zero-width: skip without advancing cursor */
        return;
    }
    if (w == 2 && t->cols < 2) {
        w = 1;
    }

    t->last_cp = cp;

    if (t->cur.pending_wrap) {
        if (t->modes & TERM_MODE_WRAP) {
            t->active->lines[t->cur.y].wrapped = true;
            t->cur.x = 0u;
            term__linefeed(t);
        } else {
            t->cur.pending_wrap = false;
        }
    }

    /* Wide character at last column wraps before printing */
    if (w == 2 && t->cur.x + 1u >= t->cols) {
        if (t->modes & TERM_MODE_WRAP) {
            grid_set_cell(t->active, t->cur.x, t->cur.y, cell_blank(t->cur.bg));
            t->active->lines[t->cur.y].wrapped = true;
            t->cur.x = 0u;
            term__linefeed(t);
        } else {
            return;
        }
    }

    if (t->modes & TERM_MODE_INSERT) {
        grid_insert_chars(t->active, t->cur.y, t->cur.x, (u16)w, t->cur.bg);
    }

    Cell cell;
    cell.cp    = cp;
    cell.fg    = t->cur.fg;
    cell.bg    = t->cur.bg;
    cell.attrs = t->cur.attrs;
    cell.width = (u8)w;
    cell._pad  = 0u;
    grid_set_cell(t->active, t->cur.x, t->cur.y, cell);

    if (t->cur.x + (u16)w >= t->cols) {
        if (t->modes & TERM_MODE_WRAP) {
            t->cur.x            = (u16)(t->cols - 1u);
            t->cur.pending_wrap = true;
        } else {
            t->cur.x = (u16)(t->cols - 1u);
        }
    } else {
        t->cur.x = (u16)(t->cur.x + (u16)w);
    }
}

static void term__switch_alt(Term *t, bool use_alt, bool clear_alt) {
    if (use_alt && !t->using_alt) {
        t->saved_primary = t->cur;
        t->using_alt     = true;
        t->active        = &t->alt;
        if (clear_alt) {
            grid_clear_rect(t->active, 0u, 0u, t->cols, t->rows, color_default());
        }
        grid_mark_all_dirty(t->active);
    } else if (!use_alt && t->using_alt) {
        t->using_alt = false;
        t->active    = &t->primary;
        t->cur       = t->saved_primary;
        if (t->cur.x >= t->cols) t->cur.x = (u16)(t->cols - 1u);
        if (t->cur.y >= t->rows) t->cur.y = (u16)(t->rows - 1u);
        grid_mark_all_dirty(t->active);
    }
}

static void term__set_private_mode(Term *t, i32 mode, bool on) {
    switch (mode) {
        case 1:
            if (on) t->modes |= TERM_MODE_APP_CURSOR;
            else    t->modes &= ~TERM_MODE_APP_CURSOR;
            break;
        case 6:
            if (on) t->modes |= TERM_MODE_ORIGIN;
            else    t->modes &= ~TERM_MODE_ORIGIN;
            t->cur.origin       = on;
            t->cur.x            = 0u;
            t->cur.y            = on ? t->scroll_top : 0u;
            t->cur.pending_wrap = false;
            break;
        case 7:
            if (on) t->modes |= TERM_MODE_WRAP;
            else    t->modes &= ~TERM_MODE_WRAP;
            break;
        case 25:
            t->cur.visible = on;
            break;
        case 47:
        case 1047:
            term__switch_alt(t, on, on);
            break;
        case 1048:
            if (on) {
                if (t->using_alt) t->saved_alt = t->cur;
                else              t->saved_primary = t->cur;
            } else {
                t->cur = t->using_alt ? t->saved_alt : t->saved_primary;
                if (t->cur.x >= t->cols) t->cur.x = (u16)(t->cols - 1u);
                if (t->cur.y >= t->rows) t->cur.y = (u16)(t->rows - 1u);
            }
            break;
        case 1049:
            term__switch_alt(t, on, true);
            break;
        case 1000:
            if (on) t->modes |= TERM_MODE_MOUSE_X10;
            else    t->modes &= ~TERM_MODE_MOUSE_X10;
            break;
        case 1002:
            if (on) t->modes |= TERM_MODE_MOUSE_BTN;
            else    t->modes &= ~TERM_MODE_MOUSE_BTN;
            break;
        case 1003:
            if (on) t->modes |= TERM_MODE_MOUSE_ANY;
            else    t->modes &= ~TERM_MODE_MOUSE_ANY;
            break;
        case 1004:
            if (on) t->modes |= TERM_MODE_FOCUS_EVENTS;
            else    t->modes &= ~TERM_MODE_FOCUS_EVENTS;
            break;
        case 1006:
            if (on) t->modes |= TERM_MODE_MOUSE_SGR;
            else    t->modes &= ~TERM_MODE_MOUSE_SGR;
            break;
        case 2004:
            if (on) t->modes |= TERM_MODE_BRACKET_PASTE;
            else    t->modes &= ~TERM_MODE_BRACKET_PASTE;
            break;
        case 2026:
            if (on) t->modes |= TERM_MODE_SYNC_OUT;
            else    t->modes &= ~TERM_MODE_SYNC_OUT;
            break;
        default:
            break;
    }
}

static void term__handle_sgr(Term *t, const i32 *params, usize nparams) {
    if (nparams == 0u) {
        t->cur.fg    = color_default();
        t->cur.bg    = color_default();
        t->cur.attrs = ATTR_NONE;
        return;
    }

    for (usize i = 0; i < nparams; ++i) {
        i32 p = params[i] < 0 ? 0 : params[i];
        switch (p) {
            case 0:
                t->cur.fg    = color_default();
                t->cur.bg    = color_default();
                t->cur.attrs = ATTR_NONE;
                break;
            case 1: t->cur.attrs |= ATTR_BOLD;      break;
            case 2: t->cur.attrs |= ATTR_DIM;       break;
            case 3: t->cur.attrs |= ATTR_ITALIC;    break;
            case 4: t->cur.attrs |= ATTR_UNDERLINE; break;
            case 5: t->cur.attrs |= ATTR_BLINK;     break;
            case 7: t->cur.attrs |= ATTR_REVERSE;   break;
            case 8: t->cur.attrs |= ATTR_INVISIBLE; break;
            case 9: t->cur.attrs |= ATTR_STRIKE;    break;
            case 21:
            case 22: t->cur.attrs &= (u16)~(ATTR_BOLD | ATTR_DIM); break;
            case 23: t->cur.attrs &= (u16)~ATTR_ITALIC;            break;
            case 24: t->cur.attrs &= (u16)~ATTR_UNDERLINE;         break;
            case 25: t->cur.attrs &= (u16)~ATTR_BLINK;             break;
            case 27: t->cur.attrs &= (u16)~ATTR_REVERSE;           break;
            case 28: t->cur.attrs &= (u16)~ATTR_INVISIBLE;         break;
            case 29: t->cur.attrs &= (u16)~ATTR_STRIKE;            break;
            case 39: t->cur.fg = color_default(); break;
            case 49: t->cur.bg = color_default(); break;
            case 38:
            case 48: {
                bool is_fg = (p == 38);
                if (i + 1u < nparams) {
                    i32 mode = params[i + 1u];
                    if (mode == 5 && i + 2u < nparams) {
                        i32 idx = OS_CLAMP(params[i + 2u], 0, 255);
                        if (is_fg) t->cur.fg = color_indexed((u8)idx);
                        else       t->cur.bg = color_indexed((u8)idx);
                        i += 2u;
                    } else if (mode == 2 && i + 4u < nparams) {
                        u8 r = (u8)OS_CLAMP(params[i + 2u], 0, 255);
                        u8 g = (u8)OS_CLAMP(params[i + 3u], 0, 255);
                        u8 b = (u8)OS_CLAMP(params[i + 4u], 0, 255);
                        if (is_fg) t->cur.fg = color_rgb(r, g, b);
                        else       t->cur.bg = color_rgb(r, g, b);
                        i += 4u;
                    }
                }
                break;
            }
            default:
                if (p >= 30 && p <= 37)       t->cur.fg = color_indexed((u8)(p - 30));
                else if (p >= 40 && p <= 47)  t->cur.bg = color_indexed((u8)(p - 40));
                else if (p >= 90 && p <= 97)  t->cur.fg = color_indexed((u8)(p - 90 + 8));
                else if (p >= 100 && p <= 107) t->cur.bg = color_indexed((u8)(p - 100 + 8));
                break;
        }
    }
}

/* -------------------------------------------------------------------------
 * VtParser Callbacks
 * ------------------------------------------------------------------------- */

static void term__on_print(void *ctx, u32 cp) {
    term__put_codepoint((Term *)ctx, cp);
}

static void term__on_execute(void *ctx, u8 c0) {
    Term *t = (Term *)ctx;
    switch (c0) {
        case 0x07u: /* BEL */
            if (t->hooks.on_bell) t->hooks.on_bell(t->hooks.ctx);
            break;
        case 0x08u: /* BS */
            t->cur.pending_wrap = false;
            if (t->cur.x > 0u) t->cur.x--;
            break;
        case 0x09u: /* HT */
            t->cur.pending_wrap = false;
            if (t->cur.x + 1u < t->cols) {
                u16 nx = (u16)(t->cur.x + 1u);
                while (nx + 1u < t->cols && (!t->tabstops || !t->tabstops[nx])) {
                    nx++;
                }
                t->cur.x = nx;
            }
            break;
        case 0x0Au: /* LF */
        case 0x0Bu: /* VT */
        case 0x0Cu: /* FF */
            term__linefeed(t);
            break;
        case 0x0Du: /* CR */
            t->cur.pending_wrap = false;
            t->cur.x = 0u;
            break;
        default:
            break;
    }
}

static void term__on_esc(void *ctx, u8 final, const u8 *interm, usize interm_len) {
    Term *t = (Term *)ctx;
    if (interm_len == 1u && interm[0] == '(') {
        t->cur.g0_dec_graphics = (final == '0');
        return;
    }
    if (interm_len > 0u) return;

    switch (final) {
        case '7': /* DECSC */
            if (t->using_alt) t->saved_alt = t->cur;
            else              t->saved_primary = t->cur;
            break;
        case '8': /* DECRC */
            t->cur = t->using_alt ? t->saved_alt : t->saved_primary;
            if (t->cur.x >= t->cols) t->cur.x = (u16)(t->cols - 1u);
            if (t->cur.y >= t->rows) t->cur.y = (u16)(t->rows - 1u);
            break;
        case 'D': /* IND */
            term__linefeed(t);
            break;
        case 'E': /* NEL */
            t->cur.x = 0u;
            term__linefeed(t);
            break;
        case 'H': /* HTS */
            if (t->tabstops && t->cur.x < t->cols) {
                t->tabstops[t->cur.x] = 1u;
            }
            break;
        case 'M': /* RI */
            term__reverse_index(t);
            break;
        case '=': /* DECKPAM */
            t->modes |= TERM_MODE_APP_KEYPAD;
            break;
        case '>': /* DECKPNM */
            t->modes &= ~TERM_MODE_APP_KEYPAD;
            break;
        case 'c': /* RIS */
            term_reset(t);
            break;
        default:
            break;
    }
}

static void term__on_csi(void *ctx, u8 final, u8 prefix,
                         const i32 *params, usize nparams,
                         const u8 *interm, usize interm_len) {
    Term *t = (Term *)ctx;

    /* DECSCUSR: CSI Ps SP q */
    if (prefix == 0u && interm_len == 1u && interm[0] == ' ' && final == 'q') {
        i32 style = vt_param(params, nparams, 0u, 0);
        if (style >= 0 && style <= 6) t->cur.style = (u8)style;
        return;
    }
    if (interm_len > 0u) return;

    /* Private modes: CSI ? ... h / l */
    if (prefix == '?') {
        if (final == 'h' || final == 'l') {
            bool on = (final == 'h');
            for (usize i = 0; i < nparams; ++i) {
                term__set_private_mode(t, params[i], on);
            }
        }
        return;
    }

    /* Secondary DA: CSI > c */
    if (prefix == '>' && final == 'c') {
        const char *resp = "\x1b[>0;0;0c";
        term__reply(t, resp, strlen(resp));
        return;
    }
    if (prefix != 0u) return;

    switch (final) {
        case 'A': { /* CUU */
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            u16 min_y = (t->cur.y >= t->scroll_top) ? t->scroll_top : 0u;
            t->cur.y = (t->cur.y > min_y + (u16)n) ? (u16)(t->cur.y - (u16)n) : min_y;
            t->cur.pending_wrap = false;
            break;
        }
        case 'B': /* CUD */
        case 'e': {
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            u16 max_y = (t->cur.y < t->scroll_bot) ? (u16)(t->scroll_bot - 1u) : (u16)(t->rows - 1u);
            t->cur.y = (u16)OS_MIN((i32)max_y, (i32)t->cur.y + n);
            t->cur.pending_wrap = false;
            break;
        }
        case 'C': /* CUF */
        case 'a': {
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            t->cur.x = (u16)OS_MIN((i32)(t->cols - 1u), (i32)t->cur.x + n);
            t->cur.pending_wrap = false;
            break;
        }
        case 'D': { /* CUB */
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            t->cur.x = (t->cur.x > (u16)n) ? (u16)(t->cur.x - (u16)n) : 0u;
            t->cur.pending_wrap = false;
            break;
        }
        case 'E': { /* CNL */
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            t->cur.x = 0u;
            t->cur.y = (u16)OS_MIN((i32)(t->rows - 1u), (i32)t->cur.y + n);
            t->cur.pending_wrap = false;
            break;
        }
        case 'F': { /* CPL */
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            t->cur.x = 0u;
            t->cur.y = (t->cur.y > (u16)n) ? (u16)(t->cur.y - (u16)n) : 0u;
            t->cur.pending_wrap = false;
            break;
        }
        case 'G': /* CHA */
        case '`': {
            i32 col = OS_MAX(1, vt_param(params, nparams, 0u, 1)) - 1;
            t->cur.x = (u16)OS_CLAMP(col, 0, (i32)(t->cols - 1u));
            t->cur.pending_wrap = false;
            break;
        }
        case 'd': { /* VPA */
            i32 row = OS_MAX(1, vt_param(params, nparams, 0u, 1)) - 1;
            if (t->modes & TERM_MODE_ORIGIN) {
                row += (i32)t->scroll_top;
                t->cur.y = (u16)OS_CLAMP(row, (i32)t->scroll_top, (i32)(t->scroll_bot - 1u));
            } else {
                t->cur.y = (u16)OS_CLAMP(row, 0, (i32)(t->rows - 1u));
            }
            t->cur.pending_wrap = false;
            break;
        }
        case 'H': /* CUP */
        case 'f': { /* HVP */
            i32 row = OS_MAX(1, vt_param(params, nparams, 0u, 1)) - 1;
            i32 col = OS_MAX(1, vt_param(params, nparams, 1u, 1)) - 1;
            if (t->modes & TERM_MODE_ORIGIN) {
                row += (i32)t->scroll_top;
                t->cur.y = (u16)OS_CLAMP(row, (i32)t->scroll_top, (i32)(t->scroll_bot - 1u));
            } else {
                t->cur.y = (u16)OS_CLAMP(row, 0, (i32)(t->rows - 1u));
            }
            t->cur.x = (u16)OS_CLAMP(col, 0, (i32)(t->cols - 1u));
            t->cur.pending_wrap = false;
            break;
        }
        case 'I': { /* CHT: cursor forward tabulation */
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            t->cur.pending_wrap = false;
            for (i32 k = 0; k < n && t->cur.x + 1u < t->cols; ++k) {
                u16 nx = (u16)(t->cur.x + 1u);
                while (nx + 1u < t->cols && (!t->tabstops || !t->tabstops[nx])) nx++;
                t->cur.x = nx;
            }
            break;
        }
        case 'Z': { /* CBT: cursor backward tabulation */
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            t->cur.pending_wrap = false;
            for (i32 k = 0; k < n && t->cur.x > 0u; ++k) {
                u16 nx = (u16)(t->cur.x - 1u);
                while (nx > 0u && (!t->tabstops || !t->tabstops[nx])) nx--;
                t->cur.x = nx;
            }
            break;
        }
        case 'J': { /* ED */
            i32 mode = vt_param(params, nparams, 0u, 0);
            if (mode == 0) {
                grid_clear_line(t->active, t->cur.y, t->cur.x, t->cols, t->cur.bg);
                if (t->cur.y + 1u < t->rows) {
                    grid_clear_rect(t->active, 0u, (u16)(t->cur.y + 1u), t->cols, t->rows, t->cur.bg);
                }
            } else if (mode == 1) {
                if (t->cur.y > 0u) {
                    grid_clear_rect(t->active, 0u, 0u, t->cols, t->cur.y, t->cur.bg);
                }
                grid_clear_line(t->active, t->cur.y, 0u, (u16)(t->cur.x + 1u), t->cur.bg);
            } else if (mode == 2) {
                grid_clear_rect(t->active, 0u, 0u, t->cols, t->rows, t->cur.bg);
            } else if (mode == 3) {
                scrollback_clear(&t->scrollback);
            }
            break;
        }
        case 'K': { /* EL */
            i32 mode = vt_param(params, nparams, 0u, 0);
            if (mode == 0) {
                grid_clear_line(t->active, t->cur.y, t->cur.x, t->cols, t->cur.bg);
            } else if (mode == 1) {
                grid_clear_line(t->active, t->cur.y, 0u, (u16)(t->cur.x + 1u), t->cur.bg);
            } else if (mode == 2) {
                grid_clear_line(t->active, t->cur.y, 0u, t->cols, t->cur.bg);
            }
            break;
        }
        case 'X': { /* ECH */
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            u16 end = (u16)OS_MIN((i32)t->cols, (i32)t->cur.x + n);
            grid_clear_line(t->active, t->cur.y, t->cur.x, end, t->cur.bg);
            break;
        }
        case '@': { /* ICH */
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            grid_insert_chars(t->active, t->cur.y, t->cur.x, (u16)OS_MIN(n, (i32)t->cols), t->cur.bg);
            break;
        }
        case 'P': { /* DCH */
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            grid_delete_chars(t->active, t->cur.y, t->cur.x, (u16)OS_MIN(n, (i32)t->cols), t->cur.bg);
            break;
        }
        case 'L': { /* IL */
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            if (t->cur.y >= t->scroll_top && t->cur.y < t->scroll_bot) {
                grid_scroll_down(t->active, t->cur.y, t->scroll_bot, (u16)OS_MIN(n, (i32)t->rows), t->cur.bg);
            }
            t->cur.x            = 0u;
            t->cur.pending_wrap = false;
            break;
        }
        case 'M': { /* DL */
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            if (t->cur.y >= t->scroll_top && t->cur.y < t->scroll_bot) {
                grid_scroll_up(t->active, t->cur.y, t->scroll_bot, (u16)OS_MIN(n, (i32)t->rows), t->cur.bg);
            }
            t->cur.x            = 0u;
            t->cur.pending_wrap = false;
            break;
        }
        case 'S': { /* SU */
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            grid_scroll_up(t->active, t->scroll_top, t->scroll_bot, (u16)OS_MIN(n, (i32)t->rows), t->cur.bg);
            break;
        }
        case 'T': { /* SD */
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            grid_scroll_down(t->active, t->scroll_top, t->scroll_bot, (u16)OS_MIN(n, (i32)t->rows), t->cur.bg);
            break;
        }
        case 'b': { /* REP */
            i32 n = OS_MAX(1, vt_param(params, nparams, 0u, 1));
            if (t->last_cp >= 0x20u) {
                i32 cap = OS_MIN(n, (i32)t->cols * (i32)t->rows);
                for (i32 i = 0; i < cap; ++i) {
                    term__put_codepoint(t, t->last_cp);
                }
            }
            break;
        }
        case 'g': { /* TBC */
            i32 mode = vt_param(params, nparams, 0u, 0);
            if (mode == 0 && t->tabstops && t->cur.x < t->cols) {
                t->tabstops[t->cur.x] = 0u;
            } else if (mode == 3 && t->tabstops) {
                memset(t->tabstops, 0, t->cols);
            }
            break;
        }
        case 'r': { /* DECSTBM */
            i32 top = OS_MAX(1, vt_param(params, nparams, 0u, 1)) - 1;
            i32 bot = vt_param(params, nparams, 1u, (i32)t->rows);
            if (bot <= 0 || bot > (i32)t->rows) bot = (i32)t->rows;
            if (top < bot - 1) {
                t->scroll_top = (u16)top;
                t->scroll_bot = (u16)bot;
            } else {
                t->scroll_top = 0u;
                t->scroll_bot = t->rows;
            }
            t->cur.x            = 0u;
            t->cur.y            = (t->modes & TERM_MODE_ORIGIN) ? t->scroll_top : 0u;
            t->cur.pending_wrap = false;
            break;
        }
        case 'm': /* SGR */
            term__handle_sgr(t, params, nparams);
            break;
        case 'h':
        case 'l': {
            bool on = (final == 'h');
            for (usize i = 0; i < nparams; ++i) {
                if (params[i] == 4) {
                    if (on) t->modes |= TERM_MODE_INSERT;
                    else    t->modes &= ~TERM_MODE_INSERT;
                }
            }
            break;
        }
        case 's':
            if (t->using_alt) t->saved_alt = t->cur;
            else              t->saved_primary = t->cur;
            break;
        case 'u':
            t->cur = t->using_alt ? t->saved_alt : t->saved_primary;
            if (t->cur.x >= t->cols) t->cur.x = (u16)(t->cols - 1u);
            if (t->cur.y >= t->rows) t->cur.y = (u16)(t->rows - 1u);
            break;
        case 'n': { /* DSR */
            i32 p = vt_param(params, nparams, 0u, 0);
            if (p == 5) {
                const char *ok = "\x1b[0n";
                term__reply(t, ok, strlen(ok));
            } else if (p == 6) {
                char reply[32];
                u16 rep_y = (t->modes & TERM_MODE_ORIGIN)
                    ? (u16)(t->cur.y - t->scroll_top + 1u)
                    : (u16)(t->cur.y + 1u);
                int n = snprintf(reply, sizeof(reply), "\x1b[%u;%uR",
                                 (unsigned)rep_y, (unsigned)(t->cur.x + 1u));
                if (n > 0) term__reply(t, reply, (usize)n);
            }
            break;
        }
        case 'c': { /* DA1 */
            if (vt_param(params, nparams, 0u, 0) == 0) {
                const char *da = "\x1b[?62;c";
                term__reply(t, da, strlen(da));
            }
            break;
        }
        default:
            break;
    }
}

static void term__on_osc(void *ctx, i32 cmd, Str8 payload) {
    Term *t = (Term *)ctx;
    if (cmd == 0 || cmd == 2) {
        usize n = OS_MIN(payload.len, sizeof(t->title) - 1u);
        if (n > 0u) memcpy(t->title, payload.data, n);
        t->title[n] = '\0';
        t->title_len = n;
    } else if (cmd == 52 && t->hooks.on_clipboard) {
        t->hooks.on_clipboard(t->hooks.ctx, payload);
    }
}

/* -------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

bool term_init(Term *t, Allocator alloc, u16 cols, u16 rows, usize scrollback_lines) {
    if (!t || !allocator_is_valid(alloc)) return false;
    if (cols == 0u) cols = 80u;
    if (rows == 0u) rows = 24u;
    memset(t, 0, sizeof(*t));
    t->alloc = alloc;
    t->cols  = cols;
    t->rows  = rows;

    if (!scrollback_init(&t->scrollback, alloc, scrollback_lines)) return false;
    if (!grid_init(&t->primary, alloc, cols, rows, &t->scrollback)) {
        scrollback_free(&t->scrollback);
        return false;
    }
    if (!grid_init(&t->alt, alloc, cols, rows, NULL)) {
        grid_free(&t->primary);
        scrollback_free(&t->scrollback);
        return false;
    }
    t->tabstops = alloc_array(alloc, u8, cols);
    if (!t->tabstops) {
        grid_free(&t->alt);
        grid_free(&t->primary);
        scrollback_free(&t->scrollback);
        return false;
    }

    VtCallbacks cb;
    cb.on_print   = term__on_print;
    cb.on_execute = term__on_execute;
    cb.on_esc     = term__on_esc;
    cb.on_csi     = term__on_csi;
    cb.on_osc     = term__on_osc;
    vt_parser_init(&t->parser, cb, t);

    term_reset(t);
    return true;
}

void term_free(Term *t) {
    if (!t) return;
    if (t->tabstops && t->cols > 0u) {
        alloc_delete_array(t->alloc, u8, t->tabstops, t->cols);
    }
    grid_free(&t->alt);
    grid_free(&t->primary);
    scrollback_free(&t->scrollback);
    memset(t, 0, sizeof(*t));
}

void term_reset(Term *t) {
    if (!t) return;
    t->using_alt  = false;
    t->active     = &t->primary;
    t->scroll_top = 0u;
    t->scroll_bot = t->rows;
    t->modes      = TERM_MODE_WRAP;
    t->last_cp    = 0u;
    t->title[0]   = '\0';
    t->title_len  = 0u;

    term__reset_cursor(&t->cur);
    term__reset_cursor(&t->saved_primary);
    term__reset_cursor(&t->saved_alt);
    term__reset_tabstops(t);
    vt_parser_reset(&t->parser);

    grid_clear_rect(&t->primary, 0u, 0u, t->cols, t->rows, color_default());
    grid_clear_rect(&t->alt, 0u, 0u, t->cols, t->rows, color_default());
}

bool term_resize(Term *t, u16 new_cols, u16 new_rows) {
    if (!t) return false;
    if (new_cols == 0u) new_cols = 1u;
    if (new_rows == 0u) new_rows = 1u;
    if (t->cols == new_cols && t->rows == new_rows) return true;

    if (!grid_resize(&t->primary, new_cols, new_rows, color_default())) return false;
    if (!grid_resize(&t->alt, new_cols, new_rows, color_default())) return false;

    u8 *new_tabs = alloc_array(t->alloc, u8, new_cols);
    if (!new_tabs) return false;
    alloc_delete_array(t->alloc, u8, t->tabstops, t->cols);
    t->tabstops = new_tabs;

    t->cols       = new_cols;
    t->rows       = new_rows;
    t->scroll_top = 0u;
    t->scroll_bot = new_rows;
    term__reset_tabstops(t);

    if (t->cur.x >= new_cols) t->cur.x = (u16)(new_cols - 1u);
    if (t->cur.y >= new_rows) t->cur.y = (u16)(new_rows - 1u);
    t->cur.pending_wrap = false;

    if (t->saved_primary.x >= new_cols) t->saved_primary.x = (u16)(new_cols - 1u);
    if (t->saved_primary.y >= new_rows) t->saved_primary.y = (u16)(new_rows - 1u);
    if (t->saved_alt.x >= new_cols) t->saved_alt.x = (u16)(new_cols - 1u);
    if (t->saved_alt.y >= new_rows) t->saved_alt.y = (u16)(new_rows - 1u);

    return true;
}

void term_set_hooks(Term *t, TermHooks hooks) {
    if (!t) return;
    t->hooks = hooks;
}

void term_feed(Term *t, const u8 *data, usize len) {
    if (!t || !data || len == 0u) return;
    vt_parser_feed(&t->parser, data, len);
}
