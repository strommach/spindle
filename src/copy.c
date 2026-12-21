#include "copy.h"
#include "utf8.h"

#include <string.h>

/* -------------------------------------------------------------------------
 * Base64 encoder for OSC 52 clipboard passthrough
 * ------------------------------------------------------------------------- */

static void copy__append_base64(ByteBuf *out, const u8 *src, usize len) {
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    usize i = 0u;
    while (i < len) {
        u32 a = src[i++];
        u32 b = (i < len) ? src[i++] : 0u;
        u32 c = (i < len) ? src[i++] : 0u;
        usize rem = (i > len) ? (i - len) : 0u;
        /* Track exact bytes consumed for padding */
        (void)rem;
        u32 triple = (a << 16u) | (b << 8u) | c;
        bytebuf_push_byte(out, (u8)tbl[(triple >> 18u) & 0x3Fu]);
        bytebuf_push_byte(out, (u8)tbl[(triple >> 12u) & 0x3Fu]);
        bytebuf_push_byte(out, (u8)tbl[(triple >> 6u)  & 0x3Fu]);
        bytebuf_push_byte(out, (u8)tbl[triple & 0x3Fu]);
    }
    usize mod = len % 3u;
    if (mod == 1u && out->len >= 2u) {
        out->data[out->len - 1u] = '=';
        out->data[out->len - 2u] = '=';
    } else if (mod == 2u && out->len >= 1u) {
        out->data[out->len - 1u] = '=';
    }
}

/* -------------------------------------------------------------------------
 * Helpers mapping absolute line index <-> Scrollback / Grid
 * abs_y in [-(isize)sb.count .. rows-1]
 * ------------------------------------------------------------------------- */

static usize copy__max_scroll(const Pane *pane) {
    if (!pane || pane->term.using_alt) return 0u;
    return pane->term.scrollback.count;
}

static const GridLine *copy__get_abs_line(const Pane *pane, isize abs_y) {
    if (!pane || !pane->term.active) return NULL;
    if (abs_y < 0) {
        if (pane->term.using_alt) return NULL;
        usize back = (usize)(-abs_y);
        return scrollback_get(&pane->term.scrollback, back);
    }
    if ((usize)abs_y < (usize)pane->term.active->rows) {
        return &pane->term.active->lines[abs_y];
    }
    return NULL;
}

static isize copy__cur_abs_y(const Pane *pane) {
    return (isize)pane->copy.cur_y - (isize)pane->copy.scroll_offset;
}

static void copy__move_vert(Pane *pane, isize delta) {
    u16 rows = pane->term.rows;
    if (rows == 0u) return;
    usize max_sb = copy__max_scroll(pane);

    isize abs_y = copy__cur_abs_y(pane) + delta;
    isize min_y = -(isize)max_sb;
    isize max_y = (isize)rows - 1;
    abs_y = OS_CLAMP(abs_y, min_y, max_y);

    /* Adjust scroll_offset if abs_y moves outside current visible window */
    isize vis_top = -(isize)pane->copy.scroll_offset;
    isize vis_bot = vis_top + (isize)rows - 1;
    if (abs_y < vis_top) {
        pane->copy.scroll_offset = (usize)(-abs_y);
        pane->copy.cur_y         = 0u;
    } else if (abs_y > vis_bot) {
        isize new_top = abs_y - (isize)rows + 1;
        pane->copy.scroll_offset = (new_top < 0) ? (usize)(-new_top) : 0u;
        pane->copy.cur_y         = (u16)(rows - 1u);
    } else {
        pane->copy.cur_y = (u16)(abs_y - vis_top);
    }
}

static void copy__scroll_page(Pane *pane, isize delta) {
    usize max_sb = copy__max_scroll(pane);
    isize off = (isize)pane->copy.scroll_offset - delta; /* delta < 0 scrolls up (increases offset) */
    off = OS_CLAMP(off, 0, (isize)max_sb);
    pane->copy.scroll_offset = (usize)off;
}

static u16 copy__line_last_nonspace(const GridLine *line) {
    if (!line || !line->cells || line->cols == 0u) return 0u;
    for (i32 x = (i32)line->cols - 1; x >= 0; --x) {
        u32 cp = line->cells[x].cp;
        if (cp != 0u && cp != ' ') return (u16)x;
    }
    return 0u;
}

/* -------------------------------------------------------------------------
 * Yank Selection -> paste_buf + OSC 52
 * ------------------------------------------------------------------------- */

static void copy__yank(MuxState *mux, Pane *pane) {
    if (!mux || !pane) return;
    bytebuf_clear(&mux->paste_buf);

    isize cur_abs = copy__cur_abs_y(pane);
    isize y0, y1;
    u16   x0, x1;
    bool  line_mode;

    if (pane->copy.selecting) {
        line_mode = pane->copy.line_mode;
        if (pane->copy.sel_abs_y < cur_abs ||
            (pane->copy.sel_abs_y == cur_abs && pane->copy.sel_x <= pane->copy.cur_x)) {
            y0 = pane->copy.sel_abs_y; x0 = pane->copy.sel_x;
            y1 = cur_abs;              x1 = pane->copy.cur_x;
        } else {
            y0 = cur_abs;              x0 = pane->copy.cur_x;
            y1 = pane->copy.sel_abs_y; x1 = pane->copy.sel_x;
        }
    } else {
        line_mode = true;
        y0 = y1 = cur_abs;
        x0 = 0u;
        x1 = (pane->term.cols > 0u) ? (u16)(pane->term.cols - 1u) : 0u;
    }

    for (isize ay = y0; ay <= y1; ++ay) {
        const GridLine *line = copy__get_abs_line(pane, ay);
        if (!line || !line->cells || line->cols == 0u) {
            if (ay < y1) bytebuf_push_byte(&mux->paste_buf, '\n');
            continue;
        }
        u16 sx = (!line_mode && ay == y0) ? OS_MIN(x0, (u16)(line->cols - 1u)) : 0u;
        u16 ex = (!line_mode && ay == y1) ? OS_MIN(x1, (u16)(line->cols - 1u))
                                          : (u16)(line->cols - 1u);

        /* Trim trailing spaces unless inside a single-line non-line selection */
        if (line_mode || ay < y1) {
            while (ex > sx && (line->cells[ex].cp == ' ' || line->cells[ex].cp == 0u)) {
                ex--;
            }
            if (ex == sx && (line->cells[ex].cp == ' ' || line->cells[ex].cp == 0u)) {
                /* Empty line */
                if (ay < y1 && !line->wrapped) bytebuf_push_byte(&mux->paste_buf, '\n');
                continue;
            }
        }

        for (u16 x = sx; x <= ex; ++x) {
            Cell c = line->cells[x];
            if (c.attrs & ATTR_WIDE_CONT) continue;
            u32 cp = (c.cp >= 0x20u) ? c.cp : (u32)' ';
            u8 enc[4];
            usize elen = utf8_encode(cp, enc);
            bytebuf_push(&mux->paste_buf, enc, elen);
        }

        if (ay < y1 && !line->wrapped) {
            bytebuf_push_byte(&mux->paste_buf, '\n');
        }
    }

    /* Emit OSC 52 so host terminal updates system clipboard */
    if (mux->paste_buf.len > 0u) {
        bytebuf_clear(&mux->pending_osc52);
        bytebuf_push_cstr(&mux->pending_osc52, "\x1b]52;c;");
        copy__append_base64(&mux->pending_osc52, mux->paste_buf.data, mux->paste_buf.len);
        bytebuf_push_cstr(&mux->pending_osc52, "\x1b\\");
    }
}

/* -------------------------------------------------------------------------
 * Substring Search
 * ------------------------------------------------------------------------- */

static bool copy__search(Pane *pane, int dir) {
    if (!pane || pane->copy.search_len == 0u) return false;
    Str8 needle = str8(pane->copy.search_query, pane->copy.search_len);

    isize min_y = -(isize)copy__max_scroll(pane);
    isize max_y = (isize)pane->term.rows - 1;
    isize start = copy__cur_abs_y(pane);
    isize total = max_y - min_y + 1;
    if (total <= 0) return false;

    ArenaTemp scratch = SCRATCH_BEGIN();
    Allocator sa = scratch.arena ? arena_allocator(scratch.arena) : pane->window->session->mux->alloc;
    ByteBuf row_txt;
    bytebuf_init(&row_txt, sa);

    bool found = false;
    for (isize step = 1; step <= total; ++step) {
        isize ay = start + (dir < 0 ? -step : step);
        if (ay < min_y) ay += total;
        if (ay > max_y) ay -= total;

        const GridLine *line = copy__get_abs_line(pane, ay);
        if (!line || !line->cells) continue;

        bytebuf_clear(&row_txt);
        for (u16 x = 0; x < line->cols; ++x) {
            u32 cp = line->cells[x].cp;
            if (line->cells[x].attrs & ATTR_WIDE_CONT) continue;
            bytebuf_push_byte(&row_txt, (cp >= 0x20u && cp < 0x7Fu) ? (u8)cp : (u8)' ');
        }

        isize pos = str8_find(bytebuf_str(&row_txt), needle);
        if (pos >= 0) {
            copy__move_vert(pane, ay - copy__cur_abs_y(pane));
            pane->copy.cur_x = (u16)OS_MIN((usize)pos, (usize)(pane->term.cols - 1u));
            found = true;
            break;
        }
    }

    if (!scratch.arena) bytebuf_free(&row_txt);
    scratch_end(scratch);
    return found;
}

/* -------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

void copy_enter(Pane *pane) {
    if (!pane) return;
    memset(&pane->copy, 0, sizeof(pane->copy));
    pane->copy.active = true;
    pane->copy.cur_x  = (pane->term.cols > 0u) ? OS_MIN(pane->term.cur.x, (u16)(pane->term.cols - 1u)) : 0u;
    pane->copy.cur_y  = (pane->term.rows > 0u) ? OS_MIN(pane->term.cur.y, (u16)(pane->term.rows - 1u)) : 0u;
    if (pane->window && pane->window->session) {
        pane->window->session->dirty = true;
    }
}

void copy_exit(Pane *pane) {
    if (!pane) return;
    pane->copy.active        = false;
    pane->copy.selecting     = false;
    pane->copy.scroll_offset = 0u;
    pane->copy.search_input  = false;
    if (pane->window && pane->window->session) {
        pane->window->session->dirty = true;
    }
}

void copy_handle_input(MuxState *mux, Pane *pane, const u8 *data, usize len) {
    if (!mux || !pane || !pane->copy.active || !data) return;

    u16 cols = pane->term.cols ? pane->term.cols : 1u;
    u16 rows = pane->term.rows ? pane->term.rows : 1u;
    u16 half = OS_MAX(1u, (u16)(rows / 2u));

    for (usize i = 0; i < len && pane->copy.active; ++i) {
        u8 b = data[i];

        /* Search prompt input mode */
        if (pane->copy.search_input) {
            if (b == 0x1Bu) {
                pane->copy.search_input = false;
            } else if (b == '\r' || b == '\n') {
                pane->copy.search_input = false;
                copy__search(pane, -1);
            } else if (b == 0x7Fu || b == 0x08u) {
                if (pane->copy.search_len > 0u) pane->copy.search_len--;
            } else if (b >= 0x20u && b < 0x7Fu) {
                if (pane->copy.search_len < sizeof(pane->copy.search_query) - 1u) {
                    pane->copy.search_query[pane->copy.search_len++] = (char)b;
                    pane->copy.search_query[pane->copy.search_len]   = '\0';
                }
            }
            continue;
        }

        /* Handle arrow keys (ESC [ A/B/C/D) */
        if (b == 0x1Bu && i + 2u < len && data[i + 1u] == '[') {
            u8 dir = data[i + 2u];
            i += 2u;
            switch (dir) {
                case 'A': copy__move_vert(pane, -1); break;
                case 'B': copy__move_vert(pane,  1); break;
                case 'C': if (pane->copy.cur_x + 1u < cols) pane->copy.cur_x++; break;
                case 'D': if (pane->copy.cur_x > 0u) pane->copy.cur_x--; break;
                default: break;
            }
            continue;
        }

        switch (b) {
            case 'q':
            case 0x1Bu:
                copy_exit(pane);
                break;
            case 'h':
                if (pane->copy.cur_x > 0u) pane->copy.cur_x--;
                break;
            case 'l':
                if (pane->copy.cur_x + 1u < cols) pane->copy.cur_x++;
                break;
            case 'k':
                copy__move_vert(pane, -1);
                break;
            case 'j':
                copy__move_vert(pane, 1);
                break;
            case '0':
            case '^':
                pane->copy.cur_x = 0u;
                break;
            case '$': {
                const GridLine *ln = copy__get_abs_line(pane, copy__cur_abs_y(pane));
                pane->copy.cur_x = copy__line_last_nonspace(ln);
                break;
            }
            case 0x15u: /* Ctrl-u */
                copy__scroll_page(pane, -(isize)half);
                break;
            case 0x04u: /* Ctrl-d */
                copy__scroll_page(pane, (isize)half);
                break;
            case 0x02u: /* Ctrl-b */
                copy__scroll_page(pane, -(isize)rows);
                break;
            case 0x06u: /* Ctrl-f */
                copy__scroll_page(pane, (isize)rows);
                break;
            case 'g':
                pane->copy.scroll_offset = copy__max_scroll(pane);
                pane->copy.cur_y         = 0u;
                pane->copy.cur_x         = 0u;
                break;
            case 'G':
                pane->copy.scroll_offset = 0u;
                pane->copy.cur_y         = (u16)(rows - 1u);
                break;
            case 'v':
                if (pane->copy.selecting && !pane->copy.line_mode) {
                    pane->copy.selecting = false;
                } else {
                    pane->copy.selecting = true;
                    pane->copy.line_mode = false;
                    pane->copy.sel_x     = pane->copy.cur_x;
                    pane->copy.sel_abs_y = copy__cur_abs_y(pane);
                }
                break;
            case 'V':
                if (pane->copy.selecting && pane->copy.line_mode) {
                    pane->copy.selecting = false;
                } else {
                    pane->copy.selecting = true;
                    pane->copy.line_mode = true;
                    pane->copy.sel_x     = 0u;
                    pane->copy.sel_abs_y = copy__cur_abs_y(pane);
                }
                break;
            case 'y':
            case '\r':
                copy__yank(mux, pane);
                copy_exit(pane);
                break;
            case '/':
                pane->copy.search_input    = true;
                pane->copy.search_len      = 0u;
                pane->copy.search_query[0] = '\0';
                break;
            case 'n':
                copy__search(pane, -1);
                break;
            case 'N':
                copy__search(pane, 1);
                break;
            default:
                break;
        }
    }

    if (pane->window && pane->window->session) {
        pane->window->session->dirty = true;
    }
}
