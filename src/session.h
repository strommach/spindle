/*
 * session.h - Multiplexer session, window, and pane hierarchy + compositor.
 */
#ifndef SPINDLE_SESSION_H
#define SPINDLE_SESSION_H

#include "machina/base.h"
#include "layout.h"
#include "render.h"
#include "sys_pty.h"
#include "term.h"
#include "util_buf.h"
#include "util_ring.h"

typedef struct Window  Window;
typedef struct Session Session;
typedef struct MuxState MuxState;

typedef struct CopyState {
    bool  active;
    bool  selecting;
    bool  line_mode;
    usize scroll_offset; /* Lines scrolled back from live grid (0 = live) */
    u16   cur_x;
    u16   cur_y;         /* Visible viewport row (0..pane_h-1) */
    u16   sel_x;
    isize sel_abs_y;     /* Absolute line index: negative = scrollback, >=0 = grid */
    bool  search_input;
    char  search_query[128];
    usize search_len;
} CopyState;

typedef struct Pane {
    u32         id;
    Pty         pty;
    Term        term;
    RingBuf     to_pty;
    LayoutNode *node;
    Window     *window;
    CopyState   copy;
    bool        dead;
    struct Pane *next;
    struct Pane *prev;
} Pane;

struct Window {
    u32         id;
    char        name[64];
    LayoutNode *root;
    Pane       *active_pane;
    Pane       *panes_first;
    Pane       *panes_last;
    bool        zoomed;
    Session    *session;
    Window     *next;
    Window     *prev;
};

struct Session {
    u32      id;
    char     name[64];
    Window  *active_window;
    Window  *windows_first;
    Window  *windows_last;
    u16      cols;
    u16      rows;
    bool     dirty;
    MuxState *mux;
    Session *next;
    Session *prev;
};

struct MuxState {
    Allocator alloc;
    Session  *sessions_first;
    Session  *sessions_last;
    u32       next_session_id;
    u32       next_window_id;
    u32       next_pane_id;
    char      socket_path[256];
    ByteBuf   paste_buf;
    ByteBuf   pending_osc52;
};

void     mux_init(MuxState *mux, Allocator alloc);
void     mux_free(MuxState *mux);

Session *mux_session_create(MuxState *mux, const char *name, u16 cols, u16 rows);
Session *mux_session_find(MuxState *mux, const char *name);
void     mux_session_destroy(MuxState *mux, Session *sess);
void     mux_session_resize(Session *sess, u16 cols, u16 rows);

Window  *mux_window_create(Session *sess, const char *name);
void     mux_window_close(Session *sess, Window *win);
bool     mux_window_select_index(Session *sess, usize index);
void     mux_window_next(Session *sess);
void     mux_window_prev(Session *sess);

Pane    *mux_pane_split(Window *win, SplitDir dir);
void     mux_pane_close(Window *win, Pane *pane);
bool     mux_pane_focus_dir(Window *win, int dx, int dy);
bool     mux_pane_focus_at(Window *win, u16 x, u16 y);
bool     mux_pane_resize(Window *win, int dx, int dy, u16 step_pct);
void     mux_pane_toggle_zoom(Window *win);
void     mux_pane_write_input(Pane *pane, const void *data, usize len);
void     mux_pane_paste(MuxState *mux, Pane *pane);

/* Recompute window layout and resize all pane terms & PTYs. */
void     mux_window_relayout(Window *win);

/* Reap dead PTYs across all sessions; returns true if anything changed. */
bool     mux_reap_dead_panes(MuxState *mux);

/* Composite the active window (panes, borders, copy highlight, status bar) into Screen. */
void     mux_render_session(Session *sess, Screen *scr, bool prefix_active);

#endif /* SPINDLE_SESSION_H */
