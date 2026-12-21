#include "render.h"
#include "utf8.h"

#include <string.h>

static void screen__fill(Cell *cells, usize count, Color bg) {
    Cell b = cell_blank(bg);
    for (usize i = 0; i < count; ++i) {
        cells[i] = b;
    }
}

bool screen_init(Screen *s, Allocator alloc, u16 cols, u16 rows) {
    if (!s || !allocator_is_valid(alloc)) return false;
    if (cols == 0u) cols = 1u;
    if (rows == 0u) rows = 1u;
    memset(s, 0, sizeof(*s));
    s->alloc = alloc;
    s->cols  = cols;
    s->rows  = rows;

    usize total = (usize)cols * (usize)rows;
    s->front = alloc_array_uninit(alloc, Cell, total);
    s->back  = alloc_array_uninit(alloc, Cell, total);
    if (!s->front || !s->back) {
        screen_free(s);
        return false;
    }

    screen__fill(s->front, total, color_default());
    screen__fill(s->back, total, color_default());
    s->full_redraw      = true;
    s->cur_visible      = true;
    s->last_cur_visible = true;
    return true;
}

void screen_free(Screen *s) {
    if (!s) return;
    usize total = (usize)s->cols * (usize)s->rows;
    if (s->front && total > 0u) {
        alloc_delete_array(s->alloc, Cell, s->front, total);
    }
    if (s->back && total > 0u) {
        alloc_delete_array(s->alloc, Cell, s->back, total);
    }
    memset(s, 0, sizeof(*s));
}

bool screen_resize(Screen *s, u16 cols, u16 rows) {
    if (!s) return false;
    if (cols == 0u) cols = 1u;
    if (rows == 0u) rows = 1u;
    if (s->cols == cols && s->rows == rows) return true;

    usize old_total = (usize)s->cols * (usize)s->rows;
    usize new_total = (usize)cols * (usize)rows;
    Cell *nf = alloc_array_uninit(s->alloc, Cell, new_total);
    Cell *nb = alloc_array_uninit(s->alloc, Cell, new_total);
    if (!nf || !nb) {
        if (nf) alloc_delete_array(s->alloc, Cell, nf, new_total);
        if (nb) alloc_delete_array(s->alloc, Cell, nb, new_total);
        return false;
    }

    if (s->front && old_total > 0u) alloc_delete_array(s->alloc, Cell, s->front, old_total);
    if (s->back && old_total > 0u)  alloc_delete_array(s->alloc, Cell, s->back, old_total);

    s->front = nf;
    s->back  = nb;
    s->cols  = cols;
    s->rows  = rows;
    screen__fill(s->front, new_total, color_default());
    screen__fill(s->back, new_total, color_default());
    s->full_redraw = true;
    if (s->cur_x >= cols) s->cur_x = (u16)(cols - 1u);
    if (s->cur_y >= rows) s->cur_y = (u16)(rows - 1u);
    return true;
}

void screen_invalidate(Screen *s) {
    if (!s) return;
    s->full_redraw = true;
}

void screen_clear_back(Screen *s, Color bg) {
    if (!s || !s->back) return;
    screen__fill(s->back, (usize)s->cols * (usize)s->rows, bg);
}

void screen_put_cell(Screen *s, u16 x, u16 y, Cell cell) {
    if (!s || !s->back || x >= s->cols || y >= s->rows) return;
    s->back[(usize)y * (usize)s->cols + (usize)x] = cell;
}

void screen_put_text(Screen *s, u16 x, u16 y, u16 max_w, Str8 text,
                     Color fg, Color bg, u16 attrs) {
    if (!s || !s->back || y >= s->rows || x >= s->cols || max_w == 0u) return;
    u16 limit = (u16)OS_MIN((u32)s->cols, (u32)x + (u32)max_w);
    u16 cx    = x;

    Utf8Decoder dec;
    utf8_decoder_init(&dec);
    for (usize i = 0; i < text.len && cx < limit; ++i) {
        u32 cp = 0u;
        Utf8Status st = utf8_decoder_push(&dec, text.data[i], &cp);
        if (st == UTF8_NEED_MORE) continue;
        if (st == UTF8_INVALID_REPLAY) {
            i--;
        }
        i32 w = utf8_wcwidth(cp);
        if (w <= 0) continue;
        if (w == 2 && cx + 1u >= limit) break;

        Cell c;
        c.cp    = cp;
        c.fg    = fg;
        c.bg    = bg;
        c.attrs = attrs;
        c.width = (u8)w;
        c._pad  = 0u;
        screen_put_cell(s, cx, y, c);
        if (w == 2) {
            Cell cont = c;
            cont.cp    = 0u;
            cont.attrs = (u16)(attrs | ATTR_WIDE_CONT);
            cont.width = 0u;
            screen_put_cell(s, (u16)(cx + 1u), y, cont);
        }
        cx = (u16)(cx + (u16)w);
    }
}

void screen_blit_term(Screen *s, const Term *t,
                      u16 dst_x, u16 dst_y, u16 dst_w, u16 dst_h,
                      usize scroll_offset) {
    if (!s || !s->back || !t || !t->active) return;
    if (dst_x >= s->cols || dst_y >= s->rows) return;

    u16 max_w = (u16)OS_MIN((u32)dst_w, (u32)(s->cols - dst_x));
    u16 max_h = (u16)OS_MIN((u32)dst_h, (u32)(s->rows - dst_y));

    if (t->using_alt) scroll_offset = 0u;
    if (scroll_offset > t->scrollback.count) scroll_offset = t->scrollback.count;

    Cell blank = cell_blank(color_default());
    for (u16 row = 0; row < max_h; ++row) {
        const GridLine *src_line = NULL;
        if (scroll_offset > 0u && (usize)row < scroll_offset) {
            usize lines_back = scroll_offset - (usize)row;
            src_line = scrollback_get(&t->scrollback, lines_back);
        } else {
            usize grid_row = (usize)row - scroll_offset;
            if (grid_row < (usize)t->active->rows) {
                src_line = &t->active->lines[grid_row];
            }
        }

        Cell *dst_row = &s->back[(usize)(dst_y + row) * (usize)s->cols + (usize)dst_x];
        if (!src_line || !src_line->cells) {
            for (u16 col = 0; col < max_w; ++col) dst_row[col] = blank;
            continue;
        }

        u16 copy_w = OS_MIN(max_w, src_line->cols);
        memcpy(dst_row, src_line->cells, sizeof(Cell) * (usize)copy_w);
        for (u16 col = copy_w; col < max_w; ++col) {
            dst_row[col] = blank;
        }
        /* Never leave a dangling wide char at the clipped right edge */
        if (max_w > 0u && dst_row[max_w - 1u].width == 2u) {
            dst_row[max_w - 1u] = blank;
        }
    }
}

void screen_set_cursor(Screen *s, u16 x, u16 y, bool visible, u8 style) {
    if (!s) return;
    s->cur_x       = (s->cols > 0u) ? OS_MIN(x, (u16)(s->cols - 1u)) : 0u;
    s->cur_y       = (s->rows > 0u) ? OS_MIN(y, (u16)(s->rows - 1u)) : 0u;
    s->cur_visible = visible;
    s->cur_style   = style;
}

/* -------------------------------------------------------------------------
 * ANSI Diff Emitter
 * ------------------------------------------------------------------------- */

typedef struct PenState {
    Color fg;
    Color bg;
    u16   attrs;
} PenState;

static void render__emit_color(ByteBuf *out, Color c, bool is_fg) {
    if (c.mode == COLOR_DEFAULT) {
        bytebuf_push_cstr(out, is_fg ? ";39" : ";49");
    } else if (c.mode == COLOR_INDEXED) {
        if (c.r < 8u) {
            bytebuf_push_fmt(out, ";%u", (unsigned)((is_fg ? 30u : 40u) + c.r));
        } else if (c.r < 16u) {
            bytebuf_push_fmt(out, ";%u", (unsigned)((is_fg ? 90u : 100u) + (c.r - 8u)));
        } else {
            bytebuf_push_fmt(out, is_fg ? ";38;5;%u" : ";48;5;%u", (unsigned)c.r);
        }
    } else {
        bytebuf_push_fmt(out, is_fg ? ";38;2;%u;%u;%u" : ";48;2;%u;%u;%u",
                         (unsigned)c.r, (unsigned)c.g, (unsigned)c.b);
    }
}

static void render__emit_sgr(ByteBuf *out, PenState *pen, Color fg, Color bg, u16 attrs) {
    u16 mask_attrs = (u16)(attrs & (u16)~ATTR_WIDE_CONT);
    if (pen->attrs == mask_attrs && color_eq(pen->fg, fg) && color_eq(pen->bg, bg)) {
        return;
    }

    /* If any attribute was turned off, emit clean reset + active attributes */
    bool need_reset = ((pen->attrs & (u16)~mask_attrs) != 0u);
    if (need_reset) {
        bytebuf_push_cstr(out, "\x1b[0");
        if (mask_attrs & ATTR_BOLD)      bytebuf_push_cstr(out, ";1");
        if (mask_attrs & ATTR_DIM)       bytebuf_push_cstr(out, ";2");
        if (mask_attrs & ATTR_ITALIC)    bytebuf_push_cstr(out, ";3");
        if (mask_attrs & ATTR_UNDERLINE) bytebuf_push_cstr(out, ";4");
        if (mask_attrs & ATTR_BLINK)     bytebuf_push_cstr(out, ";5");
        if (mask_attrs & ATTR_REVERSE)   bytebuf_push_cstr(out, ";7");
        if (mask_attrs & ATTR_INVISIBLE) bytebuf_push_cstr(out, ";8");
        if (mask_attrs & ATTR_STRIKE)    bytebuf_push_cstr(out, ";9");
        if (fg.mode != COLOR_DEFAULT)    render__emit_color(out, fg, true);
        if (bg.mode != COLOR_DEFAULT)    render__emit_color(out, bg, false);
        bytebuf_push_byte(out, 'm');
    } else {
        /* Incremental delta without reset */
        u16 added = (u16)(mask_attrs & (u16)~pen->attrs);
        bool fg_chg = !color_eq(pen->fg, fg);
        bool bg_chg = !color_eq(pen->bg, bg);
        bytebuf_push_cstr(out, "\x1b[");
        usize start_len = out->len;

        if (added & ATTR_BOLD)      bytebuf_push_cstr(out, ";1");
        if (added & ATTR_DIM)       bytebuf_push_cstr(out, ";2");
        if (added & ATTR_ITALIC)    bytebuf_push_cstr(out, ";3");
        if (added & ATTR_UNDERLINE) bytebuf_push_cstr(out, ";4");
        if (added & ATTR_BLINK)     bytebuf_push_cstr(out, ";5");
        if (added & ATTR_REVERSE)   bytebuf_push_cstr(out, ";7");
        if (added & ATTR_INVISIBLE) bytebuf_push_cstr(out, ";8");
        if (added & ATTR_STRIKE)    bytebuf_push_cstr(out, ";9");
        if (fg_chg)                 render__emit_color(out, fg, true);
        if (bg_chg)                 render__emit_color(out, bg, false);

        /* Strip leading ';' right after "\x1b[" */
        if (out->len > start_len && out->data[start_len] == ';') {
            memmove(out->data + start_len, out->data + start_len + 1u,
                    out->len - start_len - 1u);
            out->len--;
        }
        bytebuf_push_byte(out, 'm');
    }

    pen->fg    = fg;
    pen->bg    = bg;
    pen->attrs = mask_attrs;
}

void screen_flush(Screen *s, ByteBuf *out) {
    if (!s || !s->front || !s->back || !out) return;

    usize total = (usize)s->cols * (usize)s->rows;
    bool any_cell_changed = s->full_redraw;
    if (!any_cell_changed) {
        for (usize i = 0; i < total; ++i) {
            if (!cell_eq(s->back[i], s->front[i])) {
                any_cell_changed = true;
                break;
            }
        }
    }

    bool cur_changed = s->full_redraw ||
                       s->cur_x != s->last_cur_x ||
                       s->cur_y != s->last_cur_y ||
                       s->cur_visible != s->last_cur_visible ||
                       s->cur_style != s->last_cur_style;

    if (!any_cell_changed && !cur_changed) {
        return;
    }

    /* Begin Synchronized Output + hide cursor during update */
    bytebuf_push_cstr(out, "\x1b[?2026h\x1b[?25l");

    PenState pen;
    pen.fg    = color_default();
    pen.bg    = color_default();
    pen.attrs = ATTR_NONE;

    if (s->full_redraw) {
        bytebuf_push_cstr(out, "\x1b[0m\x1b[H");
    }

    if (any_cell_changed) {
        i32 phys_x = -1;
        i32 phys_y = -1;

        for (u16 y = 0; y < s->rows; ++y) {
            usize row_off = (usize)y * (usize)s->cols;
            for (u16 x = 0; x < s->cols; ++x) {
                Cell c = s->back[row_off + x];
                if (!s->full_redraw && cell_eq(c, s->front[row_off + x])) {
                    continue;
                }
                if (c.attrs & ATTR_WIDE_CONT) {
                    continue;
                }
                /* If the right half of a wide char changed, ensure we emit from left half */
                if (phys_x != (i32)x || phys_y != (i32)y) {
                    bytebuf_push_fmt(out, "\x1b[%u;%uH",
                                     (unsigned)(y + 1u), (unsigned)(x + 1u));
                    phys_x = (i32)x;
                    phys_y = (i32)y;
                }

                render__emit_sgr(out, &pen, c.fg, c.bg, c.attrs);

                u32 cp = (c.cp >= 0x20u) ? c.cp : (u32)' ';
                u8 enc[4];
                usize elen = utf8_encode(cp, enc);
                bytebuf_push(out, enc, elen);

                u16 advance = (c.width == 2u) ? 2u : 1u;
                phys_x += (i32)advance;
                /* Writing at the final column can trigger deferred wrap on host */
                if (phys_x >= (i32)s->cols) {
                    phys_x = -1;
                }
            }
        }

        if (pen.attrs != ATTR_NONE ||
            pen.fg.mode != COLOR_DEFAULT ||
            pen.bg.mode != COLOR_DEFAULT) {
            bytebuf_push_cstr(out, "\x1b[0m");
        }
        memcpy(s->front, s->back, sizeof(Cell) * total);
    }

    /* Update cursor style, position, and visibility */
    if (s->full_redraw || s->cur_style != s->last_cur_style) {
        bytebuf_push_fmt(out, "\x1b[%u q", (unsigned)s->cur_style);
        s->last_cur_style = s->cur_style;
    }

    bytebuf_push_fmt(out, "\x1b[%u;%uH",
                     (unsigned)(s->cur_y + 1u), (unsigned)(s->cur_x + 1u));
    if (s->cur_visible) {
        bytebuf_push_cstr(out, "\x1b[?25h");
    }

    /* End Synchronized Output */
    bytebuf_push_cstr(out, "\x1b[?2026l");

    s->last_cur_x       = s->cur_x;
    s->last_cur_y       = s->cur_y;
    s->last_cur_visible = s->cur_visible;
    s->full_redraw      = false;
}
