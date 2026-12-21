/*
 * grid.h - Packed terminal cell grid and circular scrollback history.
 */
#ifndef SPINDLE_GRID_H
#define SPINDLE_GRID_H

#include "machina/base.h"

typedef enum ColorMode {
    COLOR_DEFAULT = 0,
    COLOR_INDEXED = 1, /* r = 0..255 */
    COLOR_RGB     = 2  /* r, g, b    */
} ColorMode;

typedef struct Color {
    u8 mode;
    u8 r;
    u8 g;
    u8 b;
} Color;

OS_STATIC_INLINE Color color_default(void) {
    Color c = { COLOR_DEFAULT, 0, 0, 0 };
    return c;
}

OS_STATIC_INLINE Color color_indexed(u8 idx) {
    Color c = { COLOR_INDEXED, idx, 0, 0 };
    return c;
}

OS_STATIC_INLINE Color color_rgb(u8 r, u8 g, u8 b) {
    Color c = { COLOR_RGB, r, g, b };
    return c;
}

OS_STATIC_INLINE bool color_eq(Color a, Color b) {
    if (a.mode != b.mode) return false;
    if (a.mode == COLOR_DEFAULT) return true;
    if (a.mode == COLOR_INDEXED) return a.r == b.r;
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

typedef enum CellAttr {
    ATTR_NONE      = 0u,
    ATTR_BOLD      = 1u << 0,
    ATTR_DIM       = 1u << 1,
    ATTR_ITALIC    = 1u << 2,
    ATTR_UNDERLINE = 1u << 3,
    ATTR_BLINK     = 1u << 4,
    ATTR_REVERSE   = 1u << 5,
    ATTR_INVISIBLE = 1u << 6,
    ATTR_STRIKE    = 1u << 7,
    ATTR_WIDE_CONT = 1u << 8
} CellAttr;

typedef struct Cell {
    u32   cp;
    Color fg;
    Color bg;
    u16   attrs;
    u8    width;
    u8    _pad;
} Cell;

OS_STATIC_INLINE Cell cell_blank(Color bg) {
    Cell c;
    c.cp    = ' ';
    c.fg    = color_default();
    c.bg    = bg;
    c.attrs = ATTR_NONE;
    c.width = 1u;
    c._pad  = 0u;
    return c;
}

OS_STATIC_INLINE bool cell_eq(Cell a, Cell b) {
    return a.cp == b.cp &&
           a.attrs == b.attrs &&
           a.width == b.width &&
           color_eq(a.fg, b.fg) &&
           color_eq(a.bg, b.bg);
}

typedef struct GridLine {
    Cell *cells;
    u16   cols;
    bool  wrapped;
    bool  dirty;
} GridLine;

typedef struct Scrollback {
    Allocator alloc;
    GridLine *lines;
    usize     cap;
    usize     head;  /* Oldest valid entry index */
    usize     count; /* Number of stored lines (<= cap) */
} Scrollback;

typedef struct Grid {
    Allocator   alloc;
    GridLine   *lines;
    u16         cols;
    u16         rows;
    Scrollback *scrollback; /* Optional: non-NULL on primary screen */
} Grid;

/* Scrollback API */
bool            scrollback_init(Scrollback *sb, Allocator alloc, usize max_lines);
void            scrollback_free(Scrollback *sb);
void            scrollback_clear(Scrollback *sb);
void            scrollback_push(Scrollback *sb, const Cell *cells, u16 cols, bool wrapped);
/* lines_back = 1 returns the most recently scrolled-off line, up to sb->count */
const GridLine *scrollback_get(const Scrollback *sb, usize lines_back);

/* Grid API */
bool  grid_init(Grid *g, Allocator alloc, u16 cols, u16 rows, Scrollback *sb);
void  grid_free(Grid *g);
bool  grid_resize(Grid *g, u16 new_cols, u16 new_rows, Color bg);
void  grid_mark_all_dirty(Grid *g);
void  grid_clear_line(Grid *g, u16 y, u16 x0, u16 x1, Color bg);
void  grid_clear_rect(Grid *g, u16 x0, u16 y0, u16 x1, u16 y1, Color bg);
void  grid_scroll_up(Grid *g, u16 top, u16 bot, u16 n, Color bg);
void  grid_scroll_down(Grid *g, u16 top, u16 bot, u16 n, Color bg);
void  grid_insert_chars(Grid *g, u16 y, u16 x, u16 n, Color bg);
void  grid_delete_chars(Grid *g, u16 y, u16 x, u16 n, Color bg);
void  grid_set_cell(Grid *g, u16 x, u16 y, Cell cell);

#endif /* SPINDLE_GRID_H */
