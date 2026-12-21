#include "machina/base.h"
#include "config.h"
#include "event.h"
#include "render.h"
#include "sys_pty.h"
#include "sys_tty.h"
#include "term.h"
#include "util_buf.h"
#include "util_ring.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct SinglePaneApp {
    Tty     tty;
    Pty     pty;
    Term    term;
    Screen  screen;
    ByteBuf frame_buf;
    RingBuf to_pty;
    RingBuf to_stdout;
    bool    dirty;
    bool    running;
} SinglePaneApp;

static void on_term_reply(void *ctx, const void *data, usize len) {
    SinglePaneApp *app = (SinglePaneApp *)ctx;
    ringbuf_write(&app->to_pty, data, len);
}

static void on_stdin(int fd, u32 revents, void *ctx) {
    SinglePaneApp *app = (SinglePaneApp *)ctx;
    if (revents & (EV_READ | EV_HUP)) {
        u8 buf[4096];
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n > 0) {
            ringbuf_write(&app->to_pty, buf, (usize)n);
        } else if (n == 0) {
            app->running = false;
        }
    }
}

static void on_pty(int fd, u32 revents, void *ctx) {
    OS_DISCARD(fd);
    SinglePaneApp *app = (SinglePaneApp *)ctx;

    if (revents & (EV_READ | EV_HUP)) {
        u8 buf[8192];
        isize n = pty_read(&app->pty, buf, sizeof(buf));
        if (n > 0) {
            term_feed(&app->term, buf, (usize)n);
            app->dirty = true;
        } else if (n < 0) {
            app->running = false;
        }
    }
    if ((revents & EV_WRITE) && !ringbuf_is_empty(&app->to_pty)) {
        Str8 chunk = ringbuf_peek_contig(&app->to_pty);
        isize n = pty_write(&app->pty, chunk.data, chunk.len);
        if (n > 0) {
            ringbuf_consume(&app->to_pty, (usize)n);
        } else if (n < 0) {
            app->running = false;
        }
    }
}

static void on_stdout(int fd, u32 revents, void *ctx) {
    SinglePaneApp *app = (SinglePaneApp *)ctx;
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
    SinglePaneApp *app = (SinglePaneApp *)ctx;
    u32 flags = sigpipe_drain();
    if (flags & SIG_FLAG_WINCH) {
        u16 cols = 0, rows = 0;
        if (tty_get_size(STDIN_FILENO, &cols, &rows)) {
            app->tty.cols = cols;
            app->tty.rows = rows;
            term_resize(&app->term, cols, rows);
            screen_resize(&app->screen, cols, rows);
            pty_resize(&app->pty, cols, rows);
            app->dirty = true;
        }
    }
    if (flags & SIG_FLAG_CHLD) {
        if (pty_poll_exit(&app->pty)) {
            app->running = false;
        }
    }
    if (flags & (SIG_FLAG_TERM | SIG_FLAG_HUP)) {
        app->running = false;
    }
}

static void flush_frame(SinglePaneApp *app) {
    if (!app->dirty) return;
    screen_blit_term(&app->screen, &app->term, 0, 0, app->screen.cols, app->screen.rows, 0);
    screen_set_cursor(&app->screen, app->term.cur.x, app->term.cur.y,
                      app->term.cur.visible, app->term.cur.style);
    bytebuf_clear(&app->frame_buf);
    screen_flush(&app->screen, &app->frame_buf);
    if (app->frame_buf.len > 0u) {
        ringbuf_write(&app->to_stdout, app->frame_buf.data, app->frame_buf.len);
    }
    app->dirty = false;
}

int main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "-v") == 0 || strcmp(argv[1], "--version") == 0)) {
        printf("spindle %s\n", SPINDLE_VERSION);
        scratch_release_thread();
        return 0;
    }

    signal(SIGPIPE, SIG_IGN);

    SinglePaneApp app;
    memset(&app, 0, sizeof(app));
    app.running = true;
    app.dirty   = true;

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
    if (!term_init(&app.term, alloc, app.tty.cols, app.tty.rows, SPINDLE_SCROLLBACK_LINES) ||
        !screen_init(&app.screen, alloc, app.tty.cols, app.tty.rows) ||
        !pty_spawn(&app.pty, app.tty.cols, app.tty.rows, NULL, NULL, NULL)) {
        screen_free(&app.screen);
        term_free(&app.term);
        sigpipe_close();
        tty_restore(&app.tty);
        scratch_release_thread();
        return 1;
    }

    TermHooks hooks = { on_term_reply, NULL, NULL, &app };
    term_set_hooks(&app.term, hooks);

    bytebuf_init(&app.frame_buf, alloc);
    ringbuf_init(&app.to_pty, alloc, OS_KB(16));
    ringbuf_init(&app.to_stdout, alloc, OS_KB(256));

    /* Switch host terminal to alternate screen cleanly */
    const char *enter_alt = "\x1b[?1049h";
    ringbuf_write(&app.to_stdout, enter_alt, strlen(enter_alt));

    EventLoop loop;
    ev_init(&loop, alloc);

    u64 last_render_ns = 0u;
    const u64 min_frame_ns = (u64)SPINDLE_FRAME_INTERVAL_MS * 1000000ULL;

    while (app.running) {
        u64 now = os_time_ns();
        int timeout_ms = 250;
        if (app.dirty) {
            if (now - last_render_ns >= min_frame_ns) {
                flush_frame(&app);
                last_render_ns = now;
            } else {
                timeout_ms = (int)((min_frame_ns - (now - last_render_ns)) / 1000000ULL) + 1;
            }
        }

        ev_clear(&loop);
        ev_add(&loop, sigpipe_read_fd(), EV_READ, on_signal, &app);
        ev_add(&loop, STDIN_FILENO, EV_READ, on_stdin, &app);

        u32 pty_ev = EV_READ;
        if (!ringbuf_is_empty(&app.to_pty)) pty_ev |= EV_WRITE;
        ev_add(&loop, app.pty.master_fd, pty_ev, on_pty, &app);

        if (!ringbuf_is_empty(&app.to_stdout)) {
            ev_add(&loop, STDOUT_FILENO, EV_WRITE, on_stdout, &app);
        }

        if (ev_poll(&loop, timeout_ms) < 0) {
            break;
        }
    }

    /* Restore host terminal alternate screen & cursor */
    const char *leave_alt = "\x1b[0m\x1b[?25h\x1b[?1049l";
    ssize_t wr = write(STDOUT_FILENO, leave_alt, strlen(leave_alt));
    OS_DISCARD(wr);

    ev_free(&loop);
    ringbuf_free(&app.to_pty);
    ringbuf_free(&app.to_stdout);
    bytebuf_free(&app.frame_buf);
    pty_close(&app.pty, true);
    screen_free(&app.screen);
    term_free(&app.term);
    sigpipe_close();
    tty_restore(&app.tty);
    scratch_release_thread();
    return 0;
}
