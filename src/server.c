#include "server.h"
#include "config.h"
#include "copy.h"
#include "event.h"
#include "input.h"
#include "ipc.h"
#include "render.h"
#include "session.h"
#include "sys_tty.h"
#include "util_buf.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct Server Server;

typedef struct ClientConn {
    Server            *srv;
    IpcConn            ipc;
    Session           *session;
    Screen             screen;
    InputState         input;
    u16                cols;
    u16                rows;
    bool               attached;
    bool               dead;
    struct ClientConn *next;
    struct ClientConn *prev;
} ClientConn;

struct Server {
    Allocator   alloc;
    int         listen_fd;
    char        socket_path[256];
    MuxState    mux;
    ClientConn *clients_first;
    ClientConn *clients_last;
    ByteBuf     frame_buf;
    ByteBuf     msg_buf;
    bool        running;
    bool        had_activity;
    u64         start_ns;
};

/* -------------------------------------------------------------------------
 * Client Input Dispatch
 * ------------------------------------------------------------------------- */

static void srv__detach_client(ClientConn *c, const char *reason) {
    if (!c || c->dead) return;
    if (reason) {
        ipc_conn_send(&c->ipc, IPC_EXIT, reason, strlen(reason));
        ipc_conn_flush_tx(&c->ipc);
    }
    c->attached = false;
    c->session  = NULL;
    c->dead     = true;
}

static void srv__on_action(void *ctx, MuxAction act) {
    ClientConn *c = (ClientConn *)ctx;
    Server *srv = c->srv;
    Session *s = c->session;
    if (!s || !s->active_window) return;
    Window *w = s->active_window;

    switch (act) {
        case ACT_SEND_PREFIX: {
            u8 pfx = (u8)SPINDLE_PREFIX_KEY;
            if (w->active_pane) mux_pane_write_input(w->active_pane, &pfx, 1u);
            break;
        }
        case ACT_DETACH:
            srv__detach_client(c, "[detached]");
            return;
        case ACT_SPLIT_VERT:   mux_pane_split(w, SPLIT_VERT); break;
        case ACT_SPLIT_HORIZ:  mux_pane_split(w, SPLIT_HORIZ); break;
        case ACT_CLOSE_PANE:   if (w->active_pane) mux_pane_close(w, w->active_pane); break;
        case ACT_ZOOM_PANE:    mux_pane_toggle_zoom(w); break;
        case ACT_FOCUS_LEFT:   mux_pane_focus_dir(w, -1,  0); break;
        case ACT_FOCUS_DOWN:   mux_pane_focus_dir(w,  0,  1); break;
        case ACT_FOCUS_UP:     mux_pane_focus_dir(w,  0, -1); break;
        case ACT_FOCUS_RIGHT:  mux_pane_focus_dir(w,  1,  0); break;
        case ACT_RESIZE_LEFT:  mux_pane_resize(w, -1,  0, SPINDLE_RESIZE_STEP_PCT); break;
        case ACT_RESIZE_DOWN:  mux_pane_resize(w,  0,  1, SPINDLE_RESIZE_STEP_PCT); break;
        case ACT_RESIZE_UP:    mux_pane_resize(w,  0, -1, SPINDLE_RESIZE_STEP_PCT); break;
        case ACT_RESIZE_RIGHT: mux_pane_resize(w,  1,  0, SPINDLE_RESIZE_STEP_PCT); break;
        case ACT_WIN_NEW:      mux_window_create(s, NULL); break;
        case ACT_WIN_NEXT:     mux_window_next(s); break;
        case ACT_WIN_PREV:     mux_window_prev(s); break;
        case ACT_WIN_CLOSE:    mux_window_close(s, w); break;
        case ACT_COPY_MODE:    if (w->active_pane) copy_enter(w->active_pane); break;
        case ACT_PASTE:        if (w->active_pane) mux_pane_paste(&srv->mux, w->active_pane); break;
        case ACT_REDRAW:       screen_invalidate(&c->screen); s->dirty = true; break;
        default:
            if (act >= ACT_WIN_SELECT_0 && act <= ACT_WIN_SELECT_9) {
                mux_window_select_index(s, (usize)(act - ACT_WIN_SELECT_0));
            }
            break;
    }

    if (!s->windows_first) {
        /* Detach all clients on this dying session */
        ClientConn *cc;
        LIST_FOR_EACH(cc, srv->clients_first) {
            if (cc->session == s) {
                srv__detach_client(cc, "[exited]");
            }
        }
        mux_session_destroy(&srv->mux, s);
    }
}

static void srv__on_passthrough(void *ctx, const u8 *data, usize len) {
    ClientConn *c = (ClientConn *)ctx;
    if (c->session && c->session->active_window && c->session->active_window->active_pane) {
        mux_pane_write_input(c->session->active_window->active_pane, data, len);
    }
}

static void srv__on_mouse(void *ctx, u8 btn, u16 x, u16 y, bool pressed) {
    ClientConn *c = (ClientConn *)ctx;
    if (!c->session || !c->session->active_window) return;
    Window *w = c->session->active_window;

    /* Left-click press focuses the pane under the cursor */
    if (pressed && (btn & 0x43u) == 0u) {
        mux_pane_focus_at(w, x, y);
    }

    Pane *target = w->active_pane;
    if (!target) return;

    Rect r;
    if (w->zoomed || !target->node) {
        r.x = 0u; r.y = 0u;
        r.w = c->session->cols;
        r.h = (c->session->rows > 1u) ? (u16)(c->session->rows - 1u) : 1u;
    } else {
        r = target->node->rect;
    }

    if (x < r.x || x >= r.x + r.w || y < r.y || y >= r.y + r.h) {
        return;
    }

    u32 mouse_mask = TERM_MODE_MOUSE_X10 | TERM_MODE_MOUSE_BTN | TERM_MODE_MOUSE_ANY;
    if (target->term.modes & mouse_mask) {
        /* Translate to pane-local 1-based SGR mouse event */
        u16 lx = (u16)(x - r.x + 1u);
        u16 ly = (u16)(y - r.y + 1u);
        char seq[32];
        int n = snprintf(seq, sizeof(seq), "\x1b[<%u;%u;%u%c",
                         (unsigned)btn, (unsigned)lx, (unsigned)ly,
                         pressed ? 'M' : 'm');
        if (n > 0) {
            mux_pane_write_input(target, seq, (usize)n);
        }
    } else if (pressed && btn == 64u && !target->term.using_alt &&
               target->term.scrollback.count > 0u) {
        /* Mouse wheel up on non-mouse pane enters copy mode & scrolls up */
        copy_enter(target);
        u8 up[3] = { 'k', 'k', 'k' };
        copy_handle_input(&c->srv->mux, target, up, sizeof(up));
    }
}

/* -------------------------------------------------------------------------
 * Control Command Dispatcher (IPC_CMD -> IPC_RESP)
 * ------------------------------------------------------------------------- */

static void srv__send_resp(ClientConn *c, u8 status, Str8 body) {
    ArenaTemp scratch = SCRATCH_BEGIN();
    ByteBuf resp;
    bytebuf_init(&resp, scratch.arena ? arena_allocator(scratch.arena) : c->srv->alloc);
    bytebuf_push_byte(&resp, status);
    bytebuf_push_str(&resp, body);
    ipc_conn_send(&c->ipc, IPC_RESP, resp.data, resp.len);
    ipc_conn_flush_tx(&c->ipc);
    if (!scratch.arena) bytebuf_free(&resp);
    scratch_end(scratch);
}

static Str8 srv__next_tok(Str8 *rest) {
    while (rest->len > 0u && (rest->data[0] == ' ' || rest->data[0] == '\t')) {
        *rest = str8_skip(*rest, 1u);
    }
    usize i = 0u;
    while (i < rest->len && rest->data[i] != ' ' && rest->data[i] != '\t') {
        i++;
    }
    Str8 tok = str8_prefix(*rest, i);
    *rest = str8_skip(*rest, i);
    return tok;
}

static Session *srv__resolve_target(Server *srv, Str8 target) {
    if (target.len == 0u || str8_eq(target, str8_lit("-"))) {
        return srv->mux.sessions_first;
    }
    char buf[64];
    usize n = OS_MIN(target.len, sizeof(buf) - 1u);
    memcpy(buf, target.data, n);
    buf[n] = '\0';
    return mux_session_find(&srv->mux, buf);
}

static void srv__handle_cmd(ClientConn *c, Str8 cmd_str) {
    Server *srv = c->srv;
    Str8 rest = cmd_str;
    Str8 verb = srv__next_tok(&rest);

    ArenaTemp scratch = SCRATCH_BEGIN();
    Allocator sa = scratch.arena ? arena_allocator(scratch.arena) : srv->alloc;
    ByteBuf out;
    bytebuf_init(&out, sa);

    if (str8_eq(verb, str8_lit("ls"))) {
        Session *s;
        LIST_FOR_EACH(s, srv->mux.sessions_first) {
            usize wcount = 0u, pcount = 0u;
            Window *w;
            LIST_FOR_EACH(w, s->windows_first) {
                wcount++;
                pcount += layout_count_leaves(w->root);
            }
            usize ccount = 0u;
            ClientConn *cc;
            LIST_FOR_EACH(cc, srv->clients_first) {
                if (cc->attached && cc->session == s) ccount++;
            }
            bytebuf_push_fmt(&out, "%s: %zu windows, %zu panes (%ux%u)%s\n",
                             s->name, wcount, pcount, (unsigned)s->cols, (unsigned)s->rows,
                             ccount > 0u ? " (attached)" : "");
        }
        srv__send_resp(c, 0u, bytebuf_str(&out));
    } else if (str8_eq(verb, str8_lit("new"))) {
        Str8 name_tok = srv__next_tok(&rest);
        char name[64] = { 0 };
        if (name_tok.len > 0u) {
            usize n = OS_MIN(name_tok.len, sizeof(name) - 1u);
            memcpy(name, name_tok.data, n);
        }
        if (name[0] != '\0' && mux_session_find(&srv->mux, name)) {
            srv__send_resp(c, 1u, str8_lit("session already exists\n"));
        } else {
            Session *s = mux_session_create(&srv->mux, name, 80u, 24u);
            if (!s) {
                srv__send_resp(c, 1u, str8_lit("failed to create session\n"));
            } else {
                bytebuf_push_fmt(&out, "%s\n", s->name);
                srv__send_resp(c, 0u, bytebuf_str(&out));
            }
        }
    } else if (str8_eq(verb, str8_lit("kill"))) {
        Str8 target = srv__next_tok(&rest);
        Session *s = srv__resolve_target(srv, target);
        if (!s) {
            srv__send_resp(c, 1u, str8_lit("session not found\n"));
        } else {
            ClientConn *cc;
            LIST_FOR_EACH(cc, srv->clients_first) {
                if (cc->session == s) {
                    srv__detach_client(cc, "[session killed]");
                }
            }
            mux_session_destroy(&srv->mux, s);
            srv__send_resp(c, 0u, str8_empty());
        }
    } else if (str8_eq(verb, str8_lit("rename"))) {
        Str8 target   = srv__next_tok(&rest);
        Str8 new_name = srv__next_tok(&rest);
        Session *s = srv__resolve_target(srv, target);
        if (!s || new_name.len == 0u) {
            srv__send_resp(c, 1u, str8_lit("invalid rename target or name\n"));
        } else {
            usize n = OS_MIN(new_name.len, sizeof(s->name) - 1u);
            memcpy(s->name, new_name.data, n);
            s->name[n] = '\0';
            s->dirty = true;
            srv__send_resp(c, 0u, str8_empty());
        }
    } else if (str8_eq(verb, str8_lit("split"))) {
        Str8 dir_tok = srv__next_tok(&rest);
        Str8 target  = srv__next_tok(&rest);
        Session *s = srv__resolve_target(srv, target);
        if (!s || !s->active_window) {
            srv__send_resp(c, 1u, str8_lit("session not found\n"));
        } else {
            SplitDir dir = (dir_tok.len > 0u && dir_tok.data[0] == 'h')
                           ? SPLIT_HORIZ : SPLIT_VERT;
            Pane *p = mux_pane_split(s->active_window, dir);
            if (!p) {
                srv__send_resp(c, 1u, str8_lit("failed to split pane\n"));
            } else {
                srv__send_resp(c, 0u, str8_empty());
            }
        }
    } else if (str8_eq(verb, str8_lit("window"))) {
        Str8 sub    = srv__next_tok(&rest);
        Str8 target = srv__next_tok(&rest);
        Str8 arg    = srv__next_tok(&rest);
        Session *s = srv__resolve_target(srv, target);
        if (!s) {
            srv__send_resp(c, 1u, str8_lit("session not found\n"));
        } else if (str8_eq(sub, str8_lit("new"))) {
            char wname[64] = { 0 };
            if (arg.len > 0u) {
                usize n = OS_MIN(arg.len, sizeof(wname) - 1u);
                memcpy(wname, arg.data, n);
            }
            if (mux_window_create(s, wname)) {
                srv__send_resp(c, 0u, str8_empty());
            } else {
                srv__send_resp(c, 1u, str8_lit("failed to create window\n"));
            }
        } else if (str8_eq(sub, str8_lit("next"))) {
            mux_window_next(s);
            srv__send_resp(c, 0u, str8_empty());
        } else if (str8_eq(sub, str8_lit("prev"))) {
            mux_window_prev(s);
            srv__send_resp(c, 0u, str8_empty());
        } else if (str8_eq(sub, str8_lit("kill"))) {
            if (s->active_window) mux_window_close(s, s->active_window);
            if (!s->windows_first) {
                ClientConn *cc;
                LIST_FOR_EACH(cc, srv->clients_first) {
                    if (cc->session == s) srv__detach_client(cc, "[exited]");
                }
                mux_session_destroy(&srv->mux, s);
            }
            srv__send_resp(c, 0u, str8_empty());
        } else if (str8_eq(sub, str8_lit("rename")) && arg.len > 0u && s->active_window) {
            usize n = OS_MIN(arg.len, sizeof(s->active_window->name) - 1u);
            memcpy(s->active_window->name, arg.data, n);
            s->active_window->name[n] = '\0';
            s->dirty = true;
            srv__send_resp(c, 0u, str8_empty());
        } else if (str8_eq(sub, str8_lit("select")) && arg.len > 0u) {
            usize idx = 0u;
            for (usize i = 0; i < arg.len; ++i) {
                if (arg.data[i] >= '0' && arg.data[i] <= '9') {
                    idx = idx * 10u + (usize)(arg.data[i] - '0');
                }
            }
            if (mux_window_select_index(s, idx)) {
                srv__send_resp(c, 0u, str8_empty());
            } else {
                srv__send_resp(c, 1u, str8_lit("window index out of range\n"));
            }
        } else {
            srv__send_resp(c, 1u, str8_lit("unknown window subcommand\n"));
        }
    } else if (str8_eq(verb, str8_lit("send"))) {
        Str8 target = srv__next_tok(&rest);
        if (rest.len > 0u && rest.data[0] == ' ') {
            rest = str8_skip(rest, 1u);
        }
        Session *s = srv__resolve_target(srv, target);
        if (!s || !s->active_window || !s->active_window->active_pane) {
            srv__send_resp(c, 1u, str8_lit("session or pane not found\n"));
        } else {
            mux_pane_write_input(s->active_window->active_pane, rest.data, rest.len);
            srv__send_resp(c, 0u, str8_empty());
        }
    } else {
        srv__send_resp(c, 1u, str8_lit("unknown command\n"));
    }

    if (!scratch.arena) bytebuf_free(&out);
    scratch_end(scratch);
    c->dead = true;
}

/* -------------------------------------------------------------------------
 * Client Message Handling
 * ------------------------------------------------------------------------- */

static void srv__handle_msg(ClientConn *c, IpcMsgType type, Str8 payload) {
    Server *srv = c->srv;
    srv->had_activity = true;

    switch (type) {
        case IPC_ATTACH: {
            if (payload.len < 6u) {
                srv__detach_client(c, "invalid attach packet");
                return;
            }
            u16 cols  = ipc_get_u16(payload.data + 0);
            u16 rows  = ipc_get_u16(payload.data + 2);
            u16 flags = ipc_get_u16(payload.data + 4);
            char name[64] = { 0 };
            if (payload.len > 6u) {
                usize nlen = OS_MIN(payload.len - 6u, sizeof(name) - 1u);
                memcpy(name, payload.data + 6, nlen);
            }

            Session *s = mux_session_find(&srv->mux, name);
            if (!s && (flags & IPC_ATTACH_CREATE)) {
                s = mux_session_create(&srv->mux, name, cols, rows);
            }
            if (!s) {
                srv__detach_client(c, "spindle: session not found");
                return;
            }

            c->cols     = cols ? cols : 80u;
            c->rows     = rows ? rows : 24u;
            c->session  = s;
            c->attached = true;

            screen_free(&c->screen);
            screen_init(&c->screen, srv->alloc, c->cols, c->rows);
            mux_session_resize(s, c->cols, c->rows);
            screen_invalidate(&c->screen);
            s->dirty = true;
            break;
        }
        case IPC_DETACH:
            srv__detach_client(c, "[detached]");
            break;
        case IPC_INPUT:
            if (c->attached && c->session && payload.len > 0u) {
                Pane *ap = c->session->active_window ? c->session->active_window->active_pane : NULL;
                if (ap && ap->copy.active) {
                    copy_handle_input(&srv->mux, ap, payload.data, payload.len);
                } else {
                    bool prev_pfx = c->input.prefix_armed;
                    input_feed(&c->input, payload.data, payload.len, os_time_ns());
                    if (c->session && c->input.prefix_armed != prev_pfx) {
                        c->session->dirty = true;
                    }
                }
            }
            break;
        case IPC_RESIZE:
            if (c->attached && c->session && payload.len >= 4u) {
                u16 cols = ipc_get_u16(payload.data + 0);
                u16 rows = ipc_get_u16(payload.data + 2);
                if (cols > 0u && rows > 0u) {
                    c->cols = cols;
                    c->rows = rows;
                    screen_resize(&c->screen, cols, rows);
                    mux_session_resize(c->session, cols, rows);
                }
            }
            break;
        case IPC_CMD:
            srv__handle_cmd(c, payload);
            break;
        default:
            break;
    }
}

/* -------------------------------------------------------------------------
 * Event Loop Callbacks
 * ------------------------------------------------------------------------- */

static void srv__on_accept(int fd, u32 revents, void *ctx) {
    OS_DISCARD(revents);
    Server *srv = (Server *)ctx;
    for (;;) {
        int cfd = accept(fd, NULL, NULL);
        if (cfd < 0) break;
        sys_fd_set_nonblock(cfd);
        sys_fd_set_cloexec(cfd);

        ClientConn *c = alloc_new(srv->alloc, ClientConn);
        if (!c || !ipc_conn_init(&c->ipc, srv->alloc, cfd, OS_KB(512))) {
            if (c) {
                ipc_conn_free(&c->ipc);
                alloc_delete(srv->alloc, ClientConn, c);
            } else {
                close(cfd);
            }
            continue;
        }
        c->srv = srv;
        InputCallbacks icb = { srv__on_action, srv__on_passthrough, srv__on_mouse, c };
        input_init(&c->input, icb);
        DLL_PUSH_BACK(srv->clients_first, srv->clients_last, c);
    }
}

static void srv__on_client_io(int fd, u32 revents, void *ctx) {
    OS_DISCARD(fd);
    ClientConn *c = (ClientConn *)ctx;
    Server *srv = c->srv;

    if (revents & (EV_READ | EV_HUP | EV_ERR)) {
        if (!ipc_conn_read_rx(&c->ipc)) {
            c->dead = true;
        }
        IpcMsgType type = 0;
        while (!c->dead && ipc_conn_pop_msg(&c->ipc, &type, &srv->msg_buf)) {
            srv__handle_msg(c, type, bytebuf_str(&srv->msg_buf));
        }
    }
    if ((revents & EV_WRITE) && !c->ipc.closed) {
        if (!ipc_conn_flush_tx(&c->ipc)) {
            c->dead = true;
        }
    }
}

static void srv__on_pane_pty(int fd, u32 revents, void *ctx) {
    OS_DISCARD(fd);
    Pane *p = (Pane *)ctx;
    if (revents & (EV_READ | EV_HUP)) {
        u8 buf[8192];
        isize n = pty_read(&p->pty, buf, sizeof(buf));
        if (n > 0) {
            term_feed(&p->term, buf, (usize)n);
            p->window->session->dirty = true;
        } else if (n < 0) {
            p->dead = true;
        }
    }
    if ((revents & EV_WRITE) && !ringbuf_is_empty(&p->to_pty)) {
        Str8 chunk = ringbuf_peek_contig(&p->to_pty);
        isize n = pty_write(&p->pty, chunk.data, chunk.len);
        if (n > 0) {
            ringbuf_consume(&p->to_pty, (usize)n);
        } else if (n < 0) {
            p->dead = true;
        }
    }
}

static void srv__on_signal(int fd, u32 revents, void *ctx) {
    OS_DISCARD(fd);
    OS_DISCARD(revents);
    Server *srv = (Server *)ctx;
    u32 flags = sigpipe_drain();
    if (flags & SIG_FLAG_CHLD) {
        mux_reap_dead_panes(&srv->mux);
    }
    if (flags & (SIG_FLAG_TERM | SIG_FLAG_INT)) {
        srv->running = false;
    }
}

static void srv__cleanup_dead_clients(Server *srv) {
    ClientConn *c, *tmp;
    LIST_FOR_EACH_SAFE(c, tmp, srv->clients_first) {
        /* Detach client if its session was reaped */
        if (c->attached && c->session) {
            bool alive = false;
            Session *s;
            LIST_FOR_EACH(s, srv->mux.sessions_first) {
                if (s == c->session) { alive = true; break; }
            }
            if (!alive) {
                srv__detach_client(c, "[exited]");
            }
        }
        if (c->dead && (c->ipc.closed || ringbuf_is_empty(&c->ipc.tx))) {
            DLL_REMOVE(srv->clients_first, srv->clients_last, c);
            screen_free(&c->screen);
            ipc_conn_free(&c->ipc);
            alloc_delete(srv->alloc, ClientConn, c);
        }
    }
}

static void srv__daemonize(void) {
    if (setsid() < 0) return;
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        if (devnull > STDERR_FILENO) close(devnull);
    }
}

int server_run(const char *socket_path, bool daemonize) {
    signal(SIGPIPE, SIG_IGN);
    if (daemonize) {
        srv__daemonize();
    }

    int lfd = ipc_listen(socket_path);
    if (lfd < 0) {
        return 1;
    }

    if (!sigpipe_watch(SIG_FLAG_CHLD | SIG_FLAG_TERM | SIG_FLAG_INT)) {
        close(lfd);
        unlink(socket_path);
        return 1;
    }

    Allocator alloc = heap_allocator();
    Server srv;
    memset(&srv, 0, sizeof(srv));
    srv.alloc     = alloc;
    srv.listen_fd = lfd;
    srv.running   = true;
    srv.start_ns  = os_time_ns();
    snprintf(srv.socket_path, sizeof(srv.socket_path), "%s", socket_path);

    mux_init(&srv.mux, alloc);
    snprintf(srv.mux.socket_path, sizeof(srv.mux.socket_path), "%s", socket_path);
    bytebuf_init(&srv.frame_buf, alloc);
    bytebuf_init(&srv.msg_buf, alloc);

    EventLoop loop;
    ev_init(&loop, alloc);

    u64 last_render_ns = 0u;
    const u64 min_frame_ns = (u64)SPINDLE_FRAME_INTERVAL_MS * 1000000ULL;

    while (srv.running) {
        mux_reap_dead_panes(&srv.mux);
        srv__cleanup_dead_clients(&srv);

        u64 now = os_time_ns();
        /* Auto-exit once all sessions & clients are gone */
        if (!srv.mux.sessions_first && !srv.clients_first) {
            if (srv.had_activity || (now - srv.start_ns > 5000000000ULL)) {
                break;
            }
        }

        int timeout_ms = 250;
        /* Tick client ESC disambiguation timers */
        ClientConn *c;
        LIST_FOR_EACH(c, srv.clients_first) {
            if (!c->attached) continue;
            int rem = input_tick(&c->input, now);
            if (rem > 0 && rem < timeout_ms) timeout_ms = rem;
        }

        /* Render dirty sessions to their attached clients */
        bool any_dirty = false;
        Session *s;
        LIST_FOR_EACH(s, srv.mux.sessions_first) {
            if (s->dirty) { any_dirty = true; break; }
        }
        if (any_dirty) {
            if (now - last_render_ns >= min_frame_ns) {
                LIST_FOR_EACH(s, srv.mux.sessions_first) {
                    if (!s->dirty) continue;
                    LIST_FOR_EACH(c, srv.clients_first) {
                        if (!c->attached || c->dead || c->session != s) continue;
                        mux_render_session(s, &c->screen, c->input.prefix_armed);
                        bytebuf_clear(&srv.frame_buf);
                        screen_flush(&c->screen, &srv.frame_buf);
                        if (srv.mux.pending_osc52.len > 0u) {
                            bytebuf_push_str(&srv.frame_buf, bytebuf_str(&srv.mux.pending_osc52));
                        }
                        if (srv.frame_buf.len > 0u) {
                            ipc_conn_send(&c->ipc, IPC_RENDER,
                                          srv.frame_buf.data, srv.frame_buf.len);
                            ipc_conn_flush_tx(&c->ipc);
                        }
                    }
                    s->dirty = false;
                }
                bytebuf_clear(&srv.mux.pending_osc52);
                last_render_ns = now;
            } else {
                int rem = (int)((min_frame_ns - (now - last_render_ns)) / 1000000ULL) + 1;
                if (rem < timeout_ms) timeout_ms = rem;
            }
        }

        ev_clear(&loop);
        ev_add(&loop, sigpipe_read_fd(), EV_READ, srv__on_signal, &srv);
        ev_add(&loop, srv.listen_fd, EV_READ, srv__on_accept, &srv);

        LIST_FOR_EACH(c, srv.clients_first) {
            if (c->ipc.fd < 0 || c->ipc.closed) continue;
            u32 ev = EV_READ;
            if (!ringbuf_is_empty(&c->ipc.tx)) ev |= EV_WRITE;
            ev_add(&loop, c->ipc.fd, ev, srv__on_client_io, c);
        }

        LIST_FOR_EACH(s, srv.mux.sessions_first) {
            Window *w;
            LIST_FOR_EACH(w, s->windows_first) {
                Pane *p;
                LIST_FOR_EACH(p, w->panes_first) {
                    if (p->pty.master_fd < 0 || p->dead) continue;
                    u32 ev = EV_READ;
                    if (!ringbuf_is_empty(&p->to_pty)) ev |= EV_WRITE;
                    ev_add(&loop, p->pty.master_fd, ev, srv__on_pane_pty, p);
                }
            }
        }

        if (ev_poll(&loop, timeout_ms) < 0) break;
    }

    /* Clean shutdown */
    ClientConn *c, *ctmp;
    LIST_FOR_EACH_SAFE(c, ctmp, srv.clients_first) {
        DLL_REMOVE(srv.clients_first, srv.clients_last, c);
        screen_free(&c->screen);
        ipc_conn_free(&c->ipc);
        alloc_delete(alloc, ClientConn, c);
    }

    ev_free(&loop);
    bytebuf_free(&srv.msg_buf);
    bytebuf_free(&srv.frame_buf);
    mux_free(&srv.mux);
    sigpipe_close();
    close(srv.listen_fd);
    unlink(srv.socket_path);
    scratch_release_thread();
    return 0;
}
