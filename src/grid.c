#include "grid.h"

#include <string.h>

/* -------------------------------------------------------------------------
 * Scrollback Ring
 * ------------------------------------------------------------------------- */

bool scrollback_init(Scrollback *sb, Allocator alloc, usize max_lines) {
    if (!sb || !allocator_is_valid(alloc)) return false;
    memset(sb, 0, sizeof(*sb));
    sb->alloc = alloc;
    sb->cap   = max_lines;
    if (max_lines == 0u) return true;
    sb->lines = alloc_array(alloc, GridLine, max_lines);
    return sb->lines != NULL;
}

void scrollback_free(Scrollback *sb) {
    if (!sb) return;
    if (sb->lines) {
        for (usize i = 0; i < sb->cap; ++i) {
            if (sb->lines[i].cells && sb->lines[i].cols > 0u) {
                alloc_delete_array(sb->alloc, Cell, sb->lines[i].cells, sb->lines[i].cols);
            }
        }
        alloc_delete_array(sb->alloc, GridLine, sb->lines, sb->cap);
    }
    memset(sb, 0, sizeof(*sb));
}

void scrollback_clear(Scrollback *sb) {
    if (!sb || !sb->lines) return;
    for (usize i = 0; i < sb->cap; ++i) {
        if (sb->lines[i].cells && sb->lines[i].cols > 0u) {
            alloc_delete_array(sb->alloc, Cell, sb->lines[i].cells, sb->lines[i].cols);
            sb->lines[i].cells = NULL;
            sb->lines[i].cols  = 0u;
        }
    }
    sb->head  = 0u;
    sb->count = 0u;
}

void scrollback_push(Scrollback *sb, const Cell *cells, u16 cols, bool wrapped) {
    if (!sb || !sb->lines || sb->cap == 0u || !cells || cols == 0u) return;

    usize idx;
    if (sb->count < sb->cap) {
        idx = (sb->head + sb->count) % sb->cap;
        sb->count++;
    } else {
        idx = sb->head;
        sb->head = (sb->head + 1u) % sb->cap;
    }

    GridLine *dst = &sb->lines[idx];
    if (dst->cols != cols) {
        if (dst->cells && dst->cols > 0u) {
            alloc_delete_array(sb->alloc, Cell, dst->cells, dst->cols);
        }
        dst->cells = alloc_array_uninit(sb->alloc, Cell, cols);
        dst->cols  = dst->cells ? cols : 0u;
    }
    if (dst->cells) {
        memcpy(dst->cells, cells, sizeof(Cell) * (usize)cols);
        dst->wrapped = wrapped;
        dst->dirty   = false;
    }
}

const GridLine *scrollback_get(const Scrollback *sb, usize lines_back) {
    if (!sb || !sb->lines || lines_back == 0u || lines_back > sb->count) {
        return NULL;
    }
    usize idx = (sb->head + sb->count - lines_back) % sb->cap;
    return &sb->lines[idx];
}

/* -------------------------------------------------------------------------
 * Grid
 * ------------------------------------------------------------------------- */

static void grid__fill_cells(Cell *cells, u16 count, Color bg) {
    Cell blank = cell_blank(bg);
    for (u16 i = 0; i < count; ++i) {
        cells[i] = blank;
    }
}

static void grid__clear_wide_partner(GridLine *line, u16 x, Color bg) {
    if (!line || x >= line->cols) return;
    Cell *c = &line->cells[x];
    if ((c->attrs & ATTR_WIDE_CONT) && x > 0u) {
        line->cells[x - 1u] = cell_blank(bg);
        *c = cell_blank(bg);
    } else if (c->width == 2u && (u16)(x + 1u) < line->cols) {
        line->cells[x + 1u] = cell_blank(bg);
        *c = cell_blank(bg);
    }
}

bool grid_init(Grid *g, Allocator alloc, u16 cols, u16 rows, Scrollback *sb) {
    if (!g || !allocator_is_valid(alloc)) return false;
    if (cols == 0u) cols = 1u;
    if (rows == 0u) rows = 1u;
    memset(g, 0, sizeof(*g));
    g->alloc      = alloc;
    g->cols       = cols;
    g->rows       = rows;
    g->scrollback = sb;

    g->lines = alloc_array(alloc, GridLine, rows);
    if (!g->lines) return false;

    Color def_bg = color_default();
    for (u16 y = 0; y < rows; ++y) {
        g->lines[y].cells = alloc_array_uninit(alloc, Cell, cols);
        if (!g->lines[y].cells) {
            grid_free(g);
            return false;
        }
        g->lines[y].cols    = cols;
        g->lines[y].wrapped = false;
        g->lines[y].dirty   = true;
        grid__fill_cells(g->lines[y].cells, cols, def_bg);
    }
    return true;
}

void grid_free(Grid *g) {
    if (!g) return;
    if (g->lines) {
        for (u16 y = 0; y < g->rows; ++y) {
            if (g->lines[y].cells && g->lines[y].cols > 0u) {
                alloc_delete_array(g->alloc, Cell, g->lines[y].cells, g->lines[y].cols);
            }
        }
        alloc_delete_array(g->alloc, GridLine, g->lines, g->rows);
    }
    memset(g, 0, sizeof(*g));
}

bool grid_resize(Grid *g, u16 new_cols, u16 new_rows, Color bg) {
    if (!g) return false;
    if (new_cols == 0u) new_cols = 1u;
    if (new_rows == 0u) new_rows = 1u;
    if (g->cols == new_cols && g->rows == new_rows) return true;

    GridLine *new_lines = alloc_array(g->alloc, GridLine, new_rows);
    if (!new_lines) return false;

    u16 copy_rows = OS_MIN(g->rows, new_rows);
    u16 copy_cols = OS_MIN(g->cols, new_cols);

    for (u16 y = 0; y < new_rows; ++y) {
        new_lines[y].cells = alloc_array_uninit(g->alloc, Cell, new_cols);
        if (!new_lines[y].cells) {
            for (u16 j = 0; j < y; ++j) {
                alloc_delete_array(g->alloc, Cell, new_lines[j].cells, new_cols);
            }
            alloc_delete_array(g->alloc, GridLine, new_lines, new_rows);
            return false;
        }
        new_lines[y].cols    = new_cols;
        new_lines[y].wrapped = false;
        new_lines[y].dirty   = true;
        grid__fill_cells(new_lines[y].cells, new_cols, bg);

        if (y < copy_rows) {
            memcpy(new_lines[y].cells, g->lines[y].cells, sizeof(Cell) * (usize)copy_cols);
            new_lines[y].wrapped = (new_cols == g->cols) ? g->lines[y].wrapped : false;
            /* Clean orphaned wide char cut in half at right boundary */
            if (copy_cols > 0u && new_lines[y].cells[copy_cols - 1u].width == 2u &&
                copy_cols == new_cols) {
                new_lines[y].cells[copy_cols - 1u] = cell_blank(bg);
            }
        }
    }

    for (u16 y = 0; y < g->rows; ++y) {
        if (g->lines[y].cells) {
            alloc_delete_array(g->alloc, Cell, g->lines[y].cells, g->lines[y].cols);
        }
    }
    alloc_delete_array(g->alloc, GridLine, g->lines, g->rows);

    g->lines = new_lines;
    g->cols  = new_cols;
    g->rows  = new_rows;
    return true;
}

void grid_mark_all_dirty(Grid *g) {
    if (!g || !g->lines) return;
    for (u16 y = 0; y < g->rows; ++y) {
        g->lines[y].dirty = true;
    }
}

void grid_clear_line(Grid *g, u16 y, u16 x0, u16 x1, Color bg) {
    if (!g || y >= g->rows || x0 >= g->cols) return;
    if (x1 > g->cols) x1 = g->cols;
    if (x0 >= x1) return;

    GridLine *line = &g->lines[y];
    grid__clear_wide_partner(line, x0, bg);
    if (x1 < g->cols) {
        grid__clear_wide_partner(line, x1, bg);
    }
    grid__fill_cells(line->cells + x0, (u16)(x1 - x0), bg);
    if (x0 == 0u && x1 == g->cols) {
        line->wrapped = false;
    }
    line->dirty = true;
}

void grid_clear_rect(Grid *g, u16 x0, u16 y0, u16 x1, u16 y1, Color bg) {
    if (!g) return;
    if (y1 > g->rows) y1 = g->rows;
    for (u16 y = y0; y < y1; ++y) {
        grid_clear_line(g, y, x0, x1, bg);
    }
}

void grid_scroll_up(Grid *g, u16 top, u16 bot, u16 n, Color bg) {
    if (!g || !g->lines || top >= bot || bot > g->rows || n == 0u) return;
    u16 region = (u16)(bot - top);
    if (n > region) n = region;

    /* Push scrolled-off lines from top of full screen into scrollback */
    if (top == 0u && g->scrollback) {
        for (u16 i = 0; i < n; ++i) {
            scrollback_push(g->scrollback, g->lines[i].cells, g->cols, g->lines[i].wrapped);
        }
    }

    /* Rotate line structs by n without reallocating */
    ArenaTemp scratch = SCRATCH_BEGIN();
    GridLine *saved = scratch.arena ? arena_push_array_uninit(scratch.arena, GridLine, n) : NULL;
    if (saved) {
        memcpy(saved, &g->lines[top], sizeof(GridLine) * (usize)n);
        memmove(&g->lines[top], &g->lines[top + n], sizeof(GridLine) * (usize)(region - n));
        memcpy(&g->lines[bot - n], saved, sizeof(GridLine) * (usize)n);
    } else {
        /* Fallback rotation */
        for (u16 step = 0; step < n; ++step) {
            GridLine first = g->lines[top];
            memmove(&g->lines[top], &g->lines[top + 1u], sizeof(GridLine) * (usize)(region - 1u));
            g->lines[bot - 1u] = first;
        }
    }
    scratch_end(scratch);

    for (u16 y = (u16)(bot - n); y < bot; ++y) {
        grid__fill_cells(g->lines[y].cells, g->cols, bg);
        g->lines[y].wrapped = false;
    }
    for (u16 y = top; y < bot; ++y) {
        g->lines[y].dirty = true;
    }
}

void grid_scroll_down(Grid *g, u16 top, u16 bot, u16 n, Color bg) {
    if (!g || !g->lines || top >= bot || bot > g->rows || n == 0u) return;
    u16 region = (u16)(bot - top);
    if (n > region) n = region;

    ArenaTemp scratch = SCRATCH_BEGIN();
    GridLine *saved = scratch.arena ? arena_push_array_uninit(scratch.arena, GridLine, n) : NULL;
    if (saved) {
        memcpy(saved, &g->lines[bot - n], sizeof(GridLine) * (usize)n);
        memmove(&g->lines[top + n], &g->lines[top], sizeof(GridLine) * (usize)(region - n));
        memcpy(&g->lines[top], saved, sizeof(GridLine) * (usize)n);
    } else {
        for (u16 step = 0; step < n; ++step) {
            GridLine last = g->lines[bot - 1u];
            memmove(&g->lines[top + 1u], &g->lines[top], sizeof(GridLine) * (usize)(region - 1u));
            g->lines[top] = last;
        }
    }
    scratch_end(scratch);

    for (u16 y = top; y < (u16)(top + n); ++y) {
        grid__fill_cells(g->lines[y].cells, g->cols, bg);
        g->lines[y].wrapped = false;
    }
    for (u16 y = top; y < bot; ++y) {
        g->lines[y].dirty = true;
    }
}

void grid_insert_chars(Grid *g, u16 y, u16 x, u16 n, Color bg) {
    if (!g || y >= g->rows || x >= g->cols || n == 0u) return;
    GridLine *line = &g->lines[y];
    if (n > (u16)(g->cols - x)) n = (u16)(g->cols - x);

    grid__clear_wide_partner(line, x, bg);
    u16 move_count = (u16)(g->cols - x - n);
    if (move_count > 0u) {
        memmove(&line->cells[x + n], &line->cells[x], sizeof(Cell) * (usize)move_count);
    }
    grid__fill_cells(&line->cells[x], n, bg);
    if (line->cells[g->cols - 1u].width == 2u) {
        line->cells[g->cols - 1u] = cell_blank(bg);
    }
    line->dirty = true;
}

void grid_delete_chars(Grid *g, u16 y, u16 x, u16 n, Color bg) {
    if (!g || y >= g->rows || x >= g->cols || n == 0u) return;
    GridLine *line = &g->lines[y];
    if (n > (u16)(g->cols - x)) n = (u16)(g->cols - x);

    grid__clear_wide_partner(line, x, bg);
    if ((u16)(x + n) < g->cols) {
        grid__clear_wide_partner(line, (u16)(x + n), bg);
    }

    u16 move_count = (u16)(g->cols - x - n);
    if (move_count > 0u) {
        memmove(&line->cells[x], &line->cells[x + n], sizeof(Cell) * (usize)move_count);
    }
    grid__fill_cells(&line->cells[g->cols - n], n, bg);
    line->dirty = true;
}

void grid_set_cell(Grid *g, u16 x, u16 y, Cell cell) {
    if (!g || y >= g->rows || x >= g->cols) return;
    GridLine *line = &g->lines[y];
    grid__clear_wide_partner(line, x, color_default());
    if (cell.width == 2u && (u16)(x + 1u) < g->cols) {
        grid__clear_wide_partner(line, (u16)(x + 1u), color_default());
        line->cells[x] = cell;
        Cell cont;
        cont.cp    = 0u;
        cont.fg    = cell.fg;
        cont.bg    = cell.bg;
        cont.attrs = (u16)(cell.attrs | ATTR_WIDE_CONT);
        cont.width = 0u;
        cont._pad  = 0u;
        line->cells[x + 1u] = cont;
    } else {
        line->cells[x] = cell;
    }
    line->dirty = true;
}
