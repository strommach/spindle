/*
 * render.h - Front/back cell compositor and ANSI diff renderer.
 */
#ifndef SPINDLE_RENDER_H
#define SPINDLE_RENDER_H

#include "machina/base.h"
#include "grid.h"
#include "term.h"
#include "util_buf.h"

typedef struct Screen {
    Allocator alloc;
    u16       cols;
    u16       rows;
    Cell     *front;
    Cell     *back;
    bool      full_redraw;

    u16       cur_x;
    u16       cur_y;
    bool      cur_visible;
    u8        cur_style;

    u16       last_cur_x;
    u16       last_cur_y;
    bool      last_cur_visible;
    u8        last_cur_style;
} Screen;

bool screen_init(Screen *s, Allocator alloc, u16 cols, u16 rows);
void screen_free(Screen *s);
bool screen_resize(Screen *s, u16 cols, u16 rows);
void screen_invalidate(Screen *s);

void screen_clear_back(Screen *s, Color bg);
void screen_put_cell(Screen *s, u16 x, u16 y, Cell cell);
void screen_put_text(Screen *s, u16 x, u16 y, u16 max_w, Str8 text,
                     Color fg, Color bg, u16 attrs);

/* Copies a Term's active grid (or scrollback when scroll_offset > 0 on primary)
 * into the Screen's back buffer at (dst_x, dst_y, dst_w, dst_h). */
void screen_blit_term(Screen *s, const Term *t,
                      u16 dst_x, u16 dst_y, u16 dst_w, u16 dst_h,
                      usize scroll_offset);

void screen_set_cursor(Screen *s, u16 x, u16 y, bool visible, u8 style);

/* Diffs back vs front and appends minimal ANSI output (wrapped in ?2026h..l)
 * to `out`. Emits nothing if the screen and cursor are unchanged. */
void screen_flush(Screen *s, ByteBuf *out);

#endif /* SPINDLE_RENDER_H */
