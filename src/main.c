#include "machina/base.h"
#include "config.h"
#include "event.h"
#include "input.h"
#include "render.h"
#include "session.h"
#include "sys_tty.h"
#include "util_buf.h"
#include "util_ring.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct LocalMuxApp {
    Tty        tty;
    MuxState   mux;
    Session   *sess;
    Screen     screen;
    InputState input;
    ByteBuf    frame_buf;
    RingBuf    to_stdout;
    bool       running;
} LocalMuxApp;

static void on_action(void *ctx, MuxAction act) {
    LocalMuxApp *app = (LocalMuxApp *)ctx;
    Session *s = app->sess;
    if (!s || !s->active_window) return;
    Window *w = s->active_window;

    switch (act) {
        case ACT_SEND_PREFIX: {
            u8 pfx = (u8)SPINDLE_PREFIX_KEY;
            if (w->active_pane) mux_pane_write_input(w->active_pane, &pfx, 1u);
            break;
        }
        case ACT_DETACH:       app->running = false; break;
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
        case ACT_PASTE:        if (w->active_pane) mux_pane_paste(&app->mux, w->active_pane); break;
        case ACT_REDRAW:       screen_invalidate(&app->screen); s->dirty = true; break;
        default:
            if (act >= ACT_WIN_SELECT_0 && act <= ACT_WIN_SELECT_9) {
                mux_window_select_index(s, (usize)(act - ACT_WIN_SELECT_0));
            }
            break;
    }

    if (!s->windows_first) {
        app->running = false;
    }
}

static void on_passthrough(void *ctx, const u8 *data, usize len) {
    LocalMuxApp *app = (LocalMuxApp *)ctx;
    if (app->sess && app->sess->active_window && app->sess->active_window->active_pane) {
        mux_pane_write_input(app->sess->active_window->active_pane, data, len);
    }
}

static void on_mouse_click(void *ctx, u16 x, u16 y) {
    LocalMuxApp *app = (LocalMuxApp *)ctx;
    if (app->sess && app->sess->active_window) {
        mux_pane_focus_at(app->sess->active_window, x, y);
    }
}

static void on_stdin(int fd, u32 revents, void *ctx) {
    LocalMuxApp *app = (LocalMuxApp *)ctx;
    if (revents & (EV_READ | EV_HUP)) {
        u8 buf[4096];
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n > 0) {
            bool prev_pfx = app->input.prefix_armed;
            input_feed(&app->input, buf, (usize)n, os_time_ns());
            if (app->sess && app->input.prefix_armed != prev_pfx) {
                app->sess->dirty = true;
            }
        } else if (n == 0) {
            app->running = false;
        }
    }
}

static void on_pane_pty(int fd, u32 revents, void *ctx) {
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

static void on_stdout(int fd, u32 revents, void *ctx) {
    LocalMuxApp *app = (LocalMuxApp *)ctx;
    if ((revents & EV_WRITE) && !ringbuf_is_empty(&app->to_stdout)) {
        Str8 chunk = ringbuf_peek_contig(&app->to_stdout);
        ssize_t n;
        do {
            n = write(fd, chunk.data, chunk.len);
        } while (n < 0 && errno == EINTR);
        if (n > 0) {
            ringbuf_consume(&app->to_stdout, (usize)n);
        } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            app->running = false;
        }
    }
}

static void on_signal(int fd, u32 revents, void *ctx) {
    OS_DISCARD(fd);
    OS_DISCARD(revents);
    LocalMuxApp *app = (LocalMuxApp *)ctx;
    u32 flags = sigpipe_drain();
    if (flags & SIG_FLAG_WINCH) {
        u16 cols = 0, rows = 0;
        if (tty_get_size(STDIN_FILENO, &cols, &rows)) {
            app->tty.cols = cols;
            app->tty.rows = rows;
            screen_resize(&app->screen, cols, rows);
            if (app->sess) mux_session_resize(app->sess, cols, rows);
        }
    }
    if (flags & SIG_FLAG_CHLD) {
        if (mux_reap_dead_panes(&app->mux) && !app->mux.sessions_first) {
            app->sess    = NULL;
            app->running = false;
        }
    }
    if (flags & (SIG_FLAG_TERM | SIG_FLAG_HUP)) {
        app->running = false;
    }
}

int main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "-v") == 0 || strcmp(argv[1], "--version") == 0)) {
        printf("spindle %s\n", SPINDLE_VERSION);
        scratch_release_thread();
        return 0;
    }

    signal(SIGPIPE, SIG_IGN);

    LocalMuxApp app;
    memset(&app, 0, sizeof(app));
    app.running = true;

    if (!tty_enter_raw(&app.tty, STDIN_FILENO)) {
        fprintf(stderr, "spindle: stdin is not a TTY\n");
        scratch_release_thread();
        return 1;
    }
    if (!sigpipe_watch(SIG_FLAG_WINCH | SIG_FLAG_CHLD | SIG_FLAG_TERM | SIG_FLAG_HUP)) {
        tty_restore(&app.tty);
        scratch_release_thread();
        return 1;
    }

    Allocator alloc = heap_allocator();
    mux_init(&app.mux, alloc);
    app.sess = mux_session_create(&app.mux, "0", app.tty.cols, app.tty.rows);
    if (!app.sess || !screen_init(&app.screen, alloc, app.tty.cols, app.tty.rows)) {
        screen_free(&app.screen);
        mux_free(&app.mux);
        sigpipe_close();
        tty_restore(&app.tty);
        scratch_release_thread();
        return 1;
    }

    InputCallbacks icb = { on_action, on_passthrough, on_mouse_click, &app };
    input_init(&app.input, icb);
    bytebuf_init(&app.frame_buf, alloc);
    ringbuf_init(&app.to_stdout, alloc, OS_KB(256));

    const char *enter_seq = "\x1b[?1049h\x1b[?1000h\x1b[?1006h";
    ringbuf_write(&app.to_stdout, enter_seq, strlen(enter_seq));

    EventLoop loop;
    ev_init(&loop, alloc);

    u64 last_render_ns = 0u;
    const u64 min_frame_ns = (u64)SPINDLE_FRAME_INTERVAL_MS * 1000000ULL;

    while (app.running && app.sess) {
        if (mux_reap_dead_panes(&app.mux) && !app.mux.sessions_first) {
            app.sess    = NULL;
            app.running = false;
            break;
        }

        u64 now = os_time_ns();
        int timeout_ms = 250;
        int esc_rem = input_tick(&app.input, now);
        if (esc_rem > 0 && esc_rem < timeout_ms) timeout_ms = esc_rem;

        if (app.sess->dirty) {
            if (now - last_render_ns >= min_frame_ns) {
                mux_render_session(app.sess, &app.screen, app.input.prefix_armed);
                bytebuf_clear(&app.frame_buf);
                screen_flush(&app.screen, &app.frame_buf);
                if (app.frame_buf.len > 0u) {
                    ringbuf_write(&app.to_stdout, app.frame_buf.data, app.frame_buf.len);
                }
                if (app.mux.pending_osc52.len > 0u) {
                    ringbuf_write(&app.to_stdout, app.mux.pending_osc52.data, app.mux.pending_osc52.len);
                    bytebuf_clear(&app.mux.pending_osc52);
                }
                app.sess->dirty = false;
                last_render_ns  = now;
            } else {
                int rem = (int)((min_frame_ns - (now - last_render_ns)) / 1000000ULL) + 1;
                if (rem < timeout_ms) timeout_ms = rem;
            }
        }

        ev_clear(&loop);
        ev_add(&loop, sigpipe_read_fd(), EV_READ, on_signal, &app);
        ev_add(&loop, STDIN_FILENO, EV_READ, on_stdin, &app);

        Window *w;
        LIST_FOR_EACH(w, app.sess->windows_first) {
            Pane *p;
            LIST_FOR_EACH(p, w->panes_first) {
                if (p->pty.master_fd < 0) continue;
                u32 ev = EV_READ;
                if (!ringbuf_is_empty(&p->to_pty)) ev |= EV_WRITE;
                ev_add(&loop, p->pty.master_fd, ev, on_pane_pty, p);
            }
        }

        if (!ringbuf_is_empty(&app.to_stdout)) {
            ev_add(&loop, STDOUT_FILENO, EV_WRITE, on_stdout, &app);
        }

        if (ev_poll(&loop, timeout_ms) < 0) break;
    }

    const char *leave_seq = "\x1b[?1006l\x1b[?1000l\x1b[0m\x1b[?25h\x1b[?1049l";
    ssize_t wr = write(STDOUT_FILENO, leave_seq, strlen(leave_seq));
    OS_DISCARD(wr);

    ev_free(&loop);
    ringbuf_free(&app.to_stdout);
    bytebuf_free(&app.frame_buf);
    screen_free(&app.screen);
    mux_free(&app.mux);
    sigpipe_close();
    tty_restore(&app.tty);
    scratch_release_thread();
    return 0;
}
