#include "session.h"
#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* -------------------------------------------------------------------------
 * Term Hooks (DSR replies & OSC 52 clipboard passthrough)
 * ------------------------------------------------------------------------- */

static void pane__on_term_reply(void *ctx, const void *data, usize len) {
    Pane *p = (Pane *)ctx;
    mux_pane_write_input(p, data, len);
}

static void pane__on_term_clipboard(void *ctx, Str8 payload) {
    Pane *p = (Pane *)ctx;
    if (!p || !p->window || !p->window->session || !p->window->session->mux) return;
    MuxState *mux = p->window->session->mux;
    bytebuf_clear(&mux->pending_osc52);
    bytebuf_push_cstr(&mux->pending_osc52, "\x1b]52;");
    bytebuf_push_str(&mux->pending_osc52, payload);
    bytebuf_push_cstr(&mux->pending_osc52, "\x1b\\");
}

/* -------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

static Rect session__viewport(const Session *sess) {
    u16 w = (sess->cols > 0u) ? sess->cols : 80u;
    u16 h = (sess->rows > 1u) ? (u16)(sess->rows - 1u) : 1u; /* Reserve bottom row for status */
    Rect r = { 0u, 0u, w, h };
    return r;
}

static Pane *pane__create(Window *win, u16 cols, u16 rows) {
    MuxState *mux = win->session->mux;
    Pane *p = alloc_new(mux->alloc, Pane);
    if (!p) return NULL;

    p->id     = mux->next_pane_id++;
    p->window = win;

    if (!term_init(&p->term, mux->alloc, cols, rows, SPINDLE_SCROLLBACK_LINES) ||
        !ringbuf_init(&p->to_pty, mux->alloc, OS_KB(16))) {
        ringbuf_free(&p->to_pty);
        term_free(&p->term);
        alloc_delete(mux->alloc, Pane, p);
        return NULL;
    }

    TermHooks hooks = { pane__on_term_reply, pane__on_term_clipboard, NULL, p };
    term_set_hooks(&p->term, hooks);

    /* Export $SPINDLE=<socket>,<session>,<pane_id> so nested CLI commands auto-target */
    char env_spindle[320];
    snprintf(env_spindle, sizeof(env_spindle), "SPINDLE=%s,%s,%u",
             mux->socket_path, win->session->name, (unsigned)p->id);
    const char *extra_env[2] = { env_spindle, NULL };

    if (!pty_spawn(&p->pty, cols, rows, NULL, NULL, extra_env)) {
        ringbuf_free(&p->to_pty);
        term_free(&p->term);
        alloc_delete(mux->alloc, Pane, p);
        return NULL;
    }

    DLL_PUSH_BACK(win->panes_first, win->panes_last, p);
    return p;
}

static void pane__destroy(Pane *p) {
    if (!p) return;
    Allocator alloc = p->window->session->mux->alloc;
    pty_close(&p->pty, true);
    ringbuf_free(&p->to_pty);
    term_free(&p->term);
    alloc_delete(alloc, Pane, p);
}

/* -------------------------------------------------------------------------
 * MuxState Lifecycle
 * ------------------------------------------------------------------------- */

void mux_init(MuxState *mux, Allocator alloc) {
    if (!mux) return;
    memset(mux, 0, sizeof(*mux));
    mux->alloc           = alloc;
    mux->next_session_id = 1u;
    mux->next_window_id  = 1u;
    mux->next_pane_id    = 1u;
    bytebuf_init(&mux->paste_buf, alloc);
    bytebuf_init(&mux->pending_osc52, alloc);
}

void mux_free(MuxState *mux) {
    if (!mux) return;
    Session *s, *tmp;
    LIST_FOR_EACH_SAFE(s, tmp, mux->sessions_first) {
        mux_session_destroy(mux, s);
    }
    bytebuf_free(&mux->paste_buf);
    bytebuf_free(&mux->pending_osc52);
    memset(mux, 0, sizeof(*mux));
}

/* -------------------------------------------------------------------------
 * Sessions
 * ------------------------------------------------------------------------- */

Session *mux_session_create(MuxState *mux, const char *name, u16 cols, u16 rows) {
    if (!mux) return NULL;
    if (cols == 0u) cols = 80u;
    if (rows == 0u) rows = 24u;

    Session *s = alloc_new(mux->alloc, Session);
    if (!s) return NULL;

    s->id    = mux->next_session_id++;
    s->cols  = cols;
    s->rows  = rows;
    s->dirty = true;
    s->mux   = mux;

    if (name && name[0] != '\0') {
        snprintf(s->name, sizeof(s->name), "%s", name);
    } else {
        snprintf(s->name, sizeof(s->name), "%u", (unsigned)(s->id - 1u));
    }

    DLL_PUSH_BACK(mux->sessions_first, mux->sessions_last, s);

    if (!mux_window_create(s, NULL)) {
        mux_session_destroy(mux, s);
        return NULL;
    }
    return s;
}

Session *mux_session_find(MuxState *mux, const char *name) {
    if (!mux) return NULL;
    if (!name || name[0] == '\0') return mux->sessions_first;
    Session *s;
    LIST_FOR_EACH(s, mux->sessions_first) {
        if (strcmp(s->name, name) == 0) return s;
    }
    return NULL;
}

void mux_session_destroy(MuxState *mux, Session *sess) {
    if (!mux || !sess) return;
    Window *w, *tmp;
    LIST_FOR_EACH_SAFE(w, tmp, sess->windows_first) {
        Pane *p, *ptmp;
        LIST_FOR_EACH_SAFE(p, ptmp, w->panes_first) {
            DLL_REMOVE(w->panes_first, w->panes_last, p);
            pane__destroy(p);
        }
        layout_free_tree(mux->alloc, w->root);
        DLL_REMOVE(sess->windows_first, sess->windows_last, w);
        alloc_delete(mux->alloc, Window, w);
    }
    DLL_REMOVE(mux->sessions_first, mux->sessions_last, sess);
    alloc_delete(mux->alloc, Session, sess);
}

void mux_session_resize(Session *sess, u16 cols, u16 rows) {
    if (!sess) return;
    if (cols == 0u) cols = 1u;
    if (rows == 0u) rows = 2u;
    if (sess->cols == cols && sess->rows == rows) return;

    sess->cols  = cols;
    sess->rows  = rows;
    sess->dirty = true;

    Window *w;
    LIST_FOR_EACH(w, sess->windows_first) {
        mux_window_relayout(w);
    }
}

/* -------------------------------------------------------------------------
 * Windows
 * ------------------------------------------------------------------------- */

Window *mux_window_create(Session *sess, const char *name) {
    if (!sess) return NULL;
    MuxState *mux = sess->mux;

    Window *w = alloc_new(mux->alloc, Window);
    if (!w) return NULL;

    w->id      = mux->next_window_id++;
    w->session = sess;

    if (name && name[0] != '\0') {
        snprintf(w->name, sizeof(w->name), "%s", name);
    } else {
        const char *sh = getenv("SHELL");
        const char *base = sh ? strrchr(sh, '/') : NULL;
        snprintf(w->name, sizeof(w->name), "%s", base ? (base + 1) : (sh ? sh : "sh"));
    }

    Rect vp = session__viewport(sess);
    Pane *p = pane__create(w, vp.w, vp.h);
    if (!p) {
        alloc_delete(mux->alloc, Window, w);
        return NULL;
    }

    w->root = layout_new_leaf(mux->alloc, p);
    if (!w->root) {
        DLL_REMOVE(w->panes_first, w->panes_last, p);
        pane__destroy(p);
        alloc_delete(mux->alloc, Window, w);
        return NULL;
    }
    p->node         = w->root;
    w->active_pane  = p;
    w->root->rect   = vp;

    DLL_PUSH_BACK(sess->windows_first, sess->windows_last, w);
    sess->active_window = w;
    sess->dirty         = true;
    return w;
}

void mux_window_close(Session *sess, Window *win) {
    if (!sess || !win) return;
    MuxState *mux = sess->mux;

    Window *fallback = win->next ? win->next : win->prev;

    Pane *p, *ptmp;
    LIST_FOR_EACH_SAFE(p, ptmp, win->panes_first) {
        DLL_REMOVE(win->panes_first, win->panes_last, p);
        pane__destroy(p);
    }
    layout_free_tree(mux->alloc, win->root);
    DLL_REMOVE(sess->windows_first, sess->windows_last, win);
    alloc_delete(mux->alloc, Window, win);

    if (sess->active_window == win) {
        sess->active_window = fallback;
    }
    sess->dirty = true;
}

bool mux_window_select_index(Session *sess, usize index) {
    if (!sess) return false;
    usize i = 0u;
    Window *w;
    LIST_FOR_EACH(w, sess->windows_first) {
        if (i == index) {
            if (sess->active_window != w) {
                sess->active_window = w;
                sess->dirty = true;
            }
            return true;
        }
        i++;
    }
    return false;
}

void mux_window_next(Session *sess) {
    if (!sess || !sess->active_window) return;
    Window *next = sess->active_window->next ? sess->active_window->next : sess->windows_first;
    if (next && next != sess->active_window) {
        sess->active_window = next;
        sess->dirty = true;
    }
}

void mux_window_prev(Session *sess) {
    if (!sess || !sess->active_window) return;
    Window *prev = sess->active_window->prev ? sess->active_window->prev : sess->windows_last;
    if (prev && prev != sess->active_window) {
        sess->active_window = prev;
        sess->dirty = true;
    }
}

/* -------------------------------------------------------------------------
 * Panes & Layout Sync
 * ------------------------------------------------------------------------- */

void mux_window_relayout(Window *win) {
    if (!win || !win->root) return;
    Rect vp = session__viewport(win->session);
    layout_compute(win->root, vp);

    if (win->zoomed && win->active_pane) {
        term_resize(&win->active_pane->term, vp.w, vp.h);
        pty_resize(&win->active_pane->pty, vp.w, vp.h);
    } else {
        Pane *p;
        LIST_FOR_EACH(p, win->panes_first) {
            if (!p->node) continue;
            Rect r = p->node->rect;
            term_resize(&p->term, r.w, r.h);
            pty_resize(&p->pty, r.w, r.h);
        }
    }
    win->session->dirty = true;
}

Pane *mux_pane_split(Window *win, SplitDir dir) {
    if (!win || !win->active_pane || !win->active_pane->node) return NULL;
    MuxState *mux = win->session->mux;

    /* Unzoom before splitting so new pane is visible immediately */
    win->zoomed = false;

    Rect cur_r = win->active_pane->node->rect;
    u16 init_w = (dir == SPLIT_VERT && cur_r.w > 2u) ? (u16)(cur_r.w / 2u) : cur_r.w;
    u16 init_h = (dir == SPLIT_HORIZ && cur_r.h > 2u) ? (u16)(cur_r.h / 2u) : cur_r.h;
    if (init_w < 1u) init_w = 1u;
    if (init_h < 1u) init_h = 1u;

    Pane *np = pane__create(win, init_w, init_h);
    if (!np) return NULL;

    LayoutNode *nn = layout_split(mux->alloc, &win->root, win->active_pane->node, dir, np);
    if (!nn) {
        DLL_REMOVE(win->panes_first, win->panes_last, np);
        pane__destroy(np);
        return NULL;
    }

    np->node         = nn;
    win->active_pane = np;
    mux_window_relayout(win);
    return np;
}

void mux_pane_close(Window *win, Pane *pane) {
    if (!win || !pane) return;
    Session  *sess = win->session;
    MuxState *mux  = sess->mux;

    LayoutNode *next_leaf = layout_remove(mux->alloc, &win->root, pane->node);
    DLL_REMOVE(win->panes_first, win->panes_last, pane);
    pane__destroy(pane);

    if (!next_leaf || !win->root) {
        mux_window_close(sess, win);
        return;
    }

    if (win->active_pane == pane) {
        win->active_pane = (Pane *)next_leaf->pane;
        win->zoomed      = false;
    }
    mux_window_relayout(win);
}

bool mux_pane_focus_dir(Window *win, int dx, int dy) {
    if (!win || !win->active_pane || !win->root || win->zoomed) return false;
    LayoutNode *nb = layout_find_neighbor(win->root, win->active_pane->node, dx, dy);
    if (!nb || !nb->pane) return false;
    win->active_pane    = (Pane *)nb->pane;
    win->session->dirty = true;
    return true;
}

bool mux_pane_focus_at(Window *win, u16 x, u16 y) {
    if (!win || !win->root || win->zoomed) return false;
    LayoutNode *hit = layout_hit_test(win->root, x, y);
    if (!hit || !hit->pane) return false;
    if (win->active_pane != (Pane *)hit->pane) {
        win->active_pane    = (Pane *)hit->pane;
        win->session->dirty = true;
        return true;
    }
    return false;
}

bool mux_pane_resize(Window *win, int dx, int dy, u16 step_pct) {
    if (!win || !win->active_pane || !win->active_pane->node || win->zoomed) return false;
    if (!layout_resize_pane(win->active_pane->node, dx, dy, step_pct)) return false;
    mux_window_relayout(win);
    return true;
}

void mux_pane_toggle_zoom(Window *win) {
    if (!win || !win->active_pane) return;
    if (layout_count_leaves(win->root) <= 1u) {
        win->zoomed = false;
        return;
    }
    win->zoomed = !win->zoomed;
    mux_window_relayout(win);
}

void mux_pane_write_input(Pane *pane, const void *data, usize len) {
    if (!pane || !data || len == 0u || pane->dead) return;
    ringbuf_write(&pane->to_pty, data, len);
}

void mux_pane_paste(MuxState *mux, Pane *pane) {
    if (!mux || !pane || mux->paste_buf.len == 0u) return;
    bool bp = (pane->term.modes & TERM_MODE_BRACKET_PASTE) != 0u;
    if (bp) mux_pane_write_input(pane, "\x1b[200~", 6u);
    mux_pane_write_input(pane, mux->paste_buf.data, mux->paste_buf.len);
    if (bp) mux_pane_write_input(pane, "\x1b[201~", 6u);
}

bool mux_reap_dead_panes(MuxState *mux) {
    if (!mux) return false;
    bool changed = false;
    Session *s, *stmp;
    LIST_FOR_EACH_SAFE(s, stmp, mux->sessions_first) {
        Window *w, *wtmp;
        LIST_FOR_EACH_SAFE(w, wtmp, s->windows_first) {
            Pane *p, *ptmp;
            LIST_FOR_EACH_SAFE(p, ptmp, w->panes_first) {
                if (!p->dead && pty_poll_exit(&p->pty)) {
                    p->dead = true;
                }
                if (p->dead) {
                    mux_pane_close(w, p);
                    changed = true;
                    /* If closing that pane closed the window, break inner loop */
                    if (!s->windows_first) break;
                    bool win_alive = false;
                    Window *chk;
                    LIST_FOR_EACH(chk, s->windows_first) {
                        if (chk == w) { win_alive = true; break; }
                    }
                    if (!win_alive) break;
                }
            }
        }
        if (!s->windows_first) {
            mux_session_destroy(mux, s);
            changed = true;
        }
    }
    return changed;
}

/* -------------------------------------------------------------------------
 * Compositor: Borders (Junction-Aware) + Panes + Status Bar
 * ------------------------------------------------------------------------- */

enum {
    BMASK_UP    = 1u << 0,
    BMASK_DOWN  = 1u << 1,
    BMASK_LEFT  = 1u << 2,
    BMASK_RIGHT = 1u << 3
};

static u32 border__glyph_for_mask(u8 m) {
    switch (m) {
        case BMASK_UP | BMASK_DOWN:                           return SPINDLE_BORDER_V;
        case BMASK_LEFT | BMASK_RIGHT:                        return SPINDLE_BORDER_H;
        case BMASK_DOWN | BMASK_RIGHT:                        return SPINDLE_BORDER_TL;
        case BMASK_DOWN | BMASK_LEFT:                         return SPINDLE_BORDER_TR;
        case BMASK_UP | BMASK_RIGHT:                          return SPINDLE_BORDER_BL;
        case BMASK_UP | BMASK_LEFT:                           return SPINDLE_BORDER_BR;
        case BMASK_LEFT | BMASK_RIGHT | BMASK_DOWN:           return SPINDLE_BORDER_TT;
        case BMASK_LEFT | BMASK_RIGHT | BMASK_UP:             return SPINDLE_BORDER_TB;
        case BMASK_UP | BMASK_DOWN | BMASK_RIGHT:             return SPINDLE_BORDER_TL_J;
        case BMASK_UP | BMASK_DOWN | BMASK_LEFT:              return SPINDLE_BORDER_TR_J;
        case BMASK_UP | BMASK_DOWN | BMASK_LEFT | BMASK_RIGHT:return SPINDLE_BORDER_X;
        default:
            if (m & (BMASK_UP | BMASK_DOWN)) return SPINDLE_BORDER_V;
            return SPINDLE_BORDER_H;
    }
}

static void border__mark_node(const LayoutNode *node, u8 *bmap, u16 w, u16 h) {
    if (!node || node->split == SPLIT_NONE) return;
    if (node->split == SPLIT_VERT) {
        u16 x = (u16)(node->first->rect.x + node->first->rect.w);
        if (x < w) {
            u16 y0 = node->rect.y;
            u16 y1 = (u16)OS_MIN((u32)h, (u32)(node->rect.y + node->rect.h));
            for (u16 y = y0; y < y1; ++y) {
                bmap[(usize)y * (usize)w + (usize)x] |= (u8)(BMASK_UP | BMASK_DOWN);
            }
            /* Connect endpoints into perpendicular borders above/below */
            if (y0 > 0u && bmap[(usize)(y0 - 1u) * (usize)w + (usize)x] != 0u) {
                bmap[(usize)(y0 - 1u) * (usize)w + (usize)x] |= (u8)BMASK_DOWN;
            }
            if (y1 < h && bmap[(usize)y1 * (usize)w + (usize)x] != 0u) {
                bmap[(usize)y1 * (usize)w + (usize)x] |= (u8)BMASK_UP;
            }
        }
    } else if (node->split == SPLIT_HORIZ) {
        u16 y = (u16)(node->first->rect.y + node->first->rect.h);
        if (y < h) {
            u16 x0 = node->rect.x;
            u16 x1 = (u16)OS_MIN((u32)w, (u32)(node->rect.x + node->rect.w));
            for (u16 x = x0; x < x1; ++x) {
                bmap[(usize)y * (usize)w + (usize)x] |= (u8)(BMASK_LEFT | BMASK_RIGHT);
            }
            if (x0 > 0u && bmap[(usize)y * (usize)w + (usize)(x0 - 1u)] != 0u) {
                bmap[(usize)y * (usize)w + (usize)(x0 - 1u)] |= (u8)BMASK_RIGHT;
            }
            if (x1 < w && bmap[(usize)y * (usize)w + (usize)x1] != 0u) {
                bmap[(usize)y * (usize)w + (usize)x1] |= (u8)BMASK_LEFT;
            }
        }
    }
    border__mark_node(node->first, bmap, w, h);
    border__mark_node(node->second, bmap, w, h);
}

static bool border__touches_rect(u16 bx, u16 by, Rect r) {
    bool v_touch = ((bx + 1u == r.x || bx == r.x + r.w) &&
                    by >= r.y && by < r.y + r.h);
    bool h_touch = ((by + 1u == r.y || by == r.y + r.h) &&
                    bx >= r.x && bx < r.x + r.w);
    return v_touch || h_touch;
}

static void render__copy_overlay(Screen *scr, const Pane *pane, Rect r) {
    if (!pane->copy.active) return;

    /* Highlight selection range in reverse video */
    if (pane->copy.selecting) {
        isize cur_abs = (isize)pane->copy.cur_y - (isize)pane->copy.scroll_offset;
        isize y0 = OS_MIN(pane->copy.sel_abs_y, cur_abs);
        isize y1 = OS_MAX(pane->copy.sel_abs_y, cur_abs);
        u16 x0 = (pane->copy.sel_abs_y < cur_abs ||
                  (pane->copy.sel_abs_y == cur_abs && pane->copy.sel_x <= pane->copy.cur_x))
                 ? pane->copy.sel_x : pane->copy.cur_x;
        u16 x1 = (pane->copy.sel_abs_y < cur_abs ||
                  (pane->copy.sel_abs_y == cur_abs && pane->copy.sel_x <= pane->copy.cur_x))
                 ? pane->copy.cur_x : pane->copy.sel_x;

        for (u16 vy = 0; vy < r.h; ++vy) {
            isize ay = (isize)vy - (isize)pane->copy.scroll_offset;
            if (ay < y0 || ay > y1) continue;
            u16 sx = 0u;
            u16 ex = (u16)(r.w - 1u);
            if (!pane->copy.line_mode) {
                if (ay == y0) sx = x0;
                if (ay == y1) ex = OS_MIN(ex, x1);
            }
            for (u16 vx = sx; vx <= ex && vx < r.w; ++vx) {
                u16 gx = (u16)(r.x + vx);
                u16 gy = (u16)(r.y + vy);
                if (gx < scr->cols && gy < scr->rows) {
                    usize idx = (usize)gy * (usize)scr->cols + (usize)gx;
                    scr->back[idx].attrs ^= (u16)ATTR_REVERSE;
                }
            }
        }
    }

    /* Small badge in top-right corner of pane showing scroll offset / search */
    char badge[96];
    int blen;
    if (pane->copy.search_input) {
        blen = snprintf(badge, sizeof(badge), " /%.*s_ ",
                        (int)pane->copy.search_len, pane->copy.search_query);
    } else {
        blen = snprintf(badge, sizeof(badge), " [COPY %zu/%zu] ",
                        pane->copy.scroll_offset, pane->term.scrollback.count);
    }
    if (blen > 0 && r.w > 2u) {
        u16 bw = (u16)OS_MIN((u32)blen, (u32)r.w);
        u16 bx = (u16)(r.x + r.w - bw);
        screen_put_text(scr, bx, r.y, bw, str8(badge, (usize)bw),
                        color_indexed(SPINDLE_COLOR_STATUS_ACTIVE_FG),
                        color_indexed(SPINDLE_COLOR_STATUS_ACTIVE_BG),
                        ATTR_BOLD);
    }
}

static void render__status_bar(Session *sess, Screen *scr, bool prefix_active) {
    if (scr->rows < 2u) return;
    u16 y = (u16)(scr->rows - 1u);

    Color bg = color_indexed(SPINDLE_COLOR_STATUS_BG);
    Color fg = color_indexed(SPINDLE_COLOR_STATUS_FG);
    Color abg = color_indexed(SPINDLE_COLOR_STATUS_ACTIVE_BG);
    Color afg = color_indexed(SPINDLE_COLOR_STATUS_ACTIVE_FG);

    Cell fill = cell_blank(bg);
    fill.fg = fg;
    for (u16 x = 0; x < scr->cols; ++x) {
        screen_put_cell(scr, x, y, fill);
    }

    u16 x = 0u;
    char sbuf[96];
    int slen = snprintf(sbuf, sizeof(sbuf), " [%s] ", sess->name);
    if (slen > 0 && x < scr->cols) {
        u16 take = (u16)OS_MIN((u32)slen, (u32)(scr->cols - x));
        screen_put_text(scr, x, y, take, str8(sbuf, (usize)take), afg, abg, ATTR_BOLD);
        x = (u16)(x + take);
    }

    usize widx = 0u;
    Window *w;
    LIST_FOR_EACH(w, sess->windows_first) {
        bool active = (w == sess->active_window);
        char wbuf[96];
        int wlen = snprintf(wbuf, sizeof(wbuf), " %zu:%s%s ",
                            widx, w->name,
                            (active && w->zoomed) ? "Z" : (active ? "*" : ""));
        if (wlen > 0 && x < scr->cols) {
            u16 take = (u16)OS_MIN((u32)wlen, (u32)(scr->cols - x));
            screen_put_text(scr, x, y, take, str8(wbuf, (usize)take),
                            active ? abg : fg, bg, active ? ATTR_BOLD : ATTR_NONE);
            x = (u16)(x + take);
        }
        widx++;
    }

    /* Right-aligned status hint: PREFIX or pane title */
    const char *right_str = NULL;
    char title_buf[80];
    if (prefix_active) {
        right_str = " [PREFIX] ";
    } else if (sess->active_window && sess->active_window->active_pane) {
        Str8 title = term_title(&sess->active_window->active_pane->term);
        if (title.len > 0u) {
            snprintf(title_buf, sizeof(title_buf), " %.*s ",
                     (int)OS_MIN(title.len, (usize)60), (const char *)title.data);
            right_str = title_buf;
        }
    }
    if (right_str) {
        usize rlen = strlen(right_str);
        if (rlen < (usize)scr->cols) {
            u16 rx = (u16)(scr->cols - (u16)rlen);
            if (rx >= x) {
                screen_put_text(scr, rx, y, (u16)rlen, str8(right_str, rlen),
                                prefix_active ? afg : fg,
                                prefix_active ? abg : bg,
                                prefix_active ? ATTR_BOLD : ATTR_NONE);
            }
        }
    }
}

void mux_render_session(Session *sess, Screen *scr, bool prefix_active) {
    if (!sess || !scr || !sess->active_window) return;
    Window *win = sess->active_window;
    Rect vp = session__viewport(sess);

    screen_clear_back(scr, color_default());

    if (win->zoomed && win->active_pane) {
        Pane *ap = win->active_pane;
        usize off = ap->copy.active ? ap->copy.scroll_offset : 0u;
        screen_blit_term(scr, &ap->term, vp.x, vp.y, vp.w, vp.h, off);
        render__copy_overlay(scr, ap, vp);
    } else {
        Pane *p;
        LIST_FOR_EACH(p, win->panes_first) {
            if (!p->node) continue;
            Rect r = p->node->rect;
            usize off = p->copy.active ? p->copy.scroll_offset : 0u;
            screen_blit_term(scr, &p->term, r.x, r.y, r.w, r.h, off);
            render__copy_overlay(scr, p, r);
        }

        /* Draw pane borders using a scratch bitmask */
        if (win->root && win->root->split != SPLIT_NONE) {
            ArenaTemp scratch = SCRATCH_BEGIN();
            usize bsize = (usize)vp.w * (usize)vp.h;
            u8 *bmap = scratch.arena ? arena_push_array(scratch.arena, u8, bsize) : NULL;
            if (bmap) {
                border__mark_node(win->root, bmap, vp.w, vp.h);
                Rect active_r = (win->active_pane && win->active_pane->node)
                                ? win->active_pane->node->rect
                                : (Rect){ 0, 0, 0, 0 };
                Color col_inact = color_indexed(SPINDLE_COLOR_BORDER_INACTIVE);
                Color col_act   = color_indexed(SPINDLE_COLOR_BORDER_ACTIVE);

                for (u16 y = 0; y < vp.h; ++y) {
                    for (u16 x = 0; x < vp.w; ++x) {
                        u8 m = bmap[(usize)y * (usize)vp.w + (usize)x];
                        if (m == 0u) continue;
                        Cell c = cell_blank(color_default());
                        c.cp = border__glyph_for_mask(m);
                        c.fg = border__touches_rect(x, y, active_r) ? col_act : col_inact;
                        screen_put_cell(scr, x, y, c);
                    }
                }
            }
            scratch_end(scratch);
        }
    }

    render__status_bar(sess, scr, prefix_active);

    /* Position cursor on active pane */
    if (win->active_pane) {
        Pane *ap = win->active_pane;
        Rect r = (win->zoomed || !ap->node) ? vp : ap->node->rect;
        if (ap->copy.active) {
            screen_set_cursor(scr,
                              (u16)(r.x + OS_MIN(ap->copy.cur_x, (u16)(r.w - 1u))),
                              (u16)(r.y + OS_MIN(ap->copy.cur_y, (u16)(r.h - 1u))),
                              true, 2u);
        } else {
            screen_set_cursor(scr,
                              (u16)(r.x + OS_MIN(ap->term.cur.x, (u16)(r.w - 1u))),
                              (u16)(r.y + OS_MIN(ap->term.cur.y, (u16)(r.h - 1u))),
                              ap->term.cur.visible, ap->term.cur.style);
        }
    }
}
