#include "machina/base.h"
#include "config.h"
#include "event.h"
#include "sys_pty.h"
#include "sys_tty.h"
#include "util_ring.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct PassthroughApp {
    Tty     tty;
    Pty     pty;
    RingBuf to_pty;
    RingBuf to_stdout;
    bool    running;
} PassthroughApp;

static void on_stdin(int fd, u32 revents, void *ctx) {
    PassthroughApp *app = (PassthroughApp *)ctx;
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
    PassthroughApp *app = (PassthroughApp *)ctx;

    if (revents & (EV_READ | EV_HUP)) {
        u8 buf[8192];
        isize n = pty_read(&app->pty, buf, sizeof(buf));
        if (n > 0) {
            ringbuf_write(&app->to_stdout, buf, (usize)n);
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
    PassthroughApp *app = (PassthroughApp *)ctx;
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
    PassthroughApp *app = (PassthroughApp *)ctx;
    u32 flags = sigpipe_drain();
    if (flags & SIG_FLAG_WINCH) {
        u16 cols = 0, rows = 0;
        if (tty_get_size(STDIN_FILENO, &cols, &rows)) {
            app->tty.cols = cols;
            app->tty.rows = rows;
            pty_resize(&app->pty, cols, rows);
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

int main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "-v") == 0 || strcmp(argv[1], "--version") == 0)) {
        printf("spindle %s\n", SPINDLE_VERSION);
        scratch_release_thread();
        return 0;
    }

    signal(SIGPIPE, SIG_IGN);

    PassthroughApp app;
    memset(&app, 0, sizeof(app));
    app.running = true;

    if (!tty_enter_raw(&app.tty, STDIN_FILENO)) {
        fprintf(stderr, "spindle: stdin is not a TTY\n");
        scratch_release_thread();
        return 1;
    }

    if (!sigpipe_watch(SIG_FLAG_WINCH | SIG_FLAG_CHLD | SIG_FLAG_TERM | SIG_FLAG_HUP)) {
        tty_restore(&app.tty);
        fprintf(stderr, "spindle: failed to initialize signal pipe\n");
        scratch_release_thread();
        return 1;
    }

    if (!pty_spawn(&app.pty, app.tty.cols, app.tty.rows, NULL, NULL, NULL)) {
        sigpipe_close();
        tty_restore(&app.tty);
        fprintf(stderr, "spindle: failed to spawn PTY\n");
        scratch_release_thread();
        return 1;
    }

    Allocator alloc = heap_allocator();
    ringbuf_init(&app.to_pty, alloc, OS_KB(16));
    ringbuf_init(&app.to_stdout, alloc, OS_KB(64));

    EventLoop loop;
    ev_init(&loop, alloc);

    while (app.running) {
        ev_clear(&loop);
        ev_add(&loop, sigpipe_read_fd(), EV_READ, on_signal, &app);
        ev_add(&loop, STDIN_FILENO, EV_READ, on_stdin, &app);

        u32 pty_ev = EV_READ;
        if (!ringbuf_is_empty(&app.to_pty)) pty_ev |= EV_WRITE;
        ev_add(&loop, app.pty.master_fd, pty_ev, on_pty, &app);

        if (!ringbuf_is_empty(&app.to_stdout)) {
            ev_add(&loop, STDOUT_FILENO, EV_WRITE, on_stdout, &app);
        }

        if (ev_poll(&loop, 250) < 0) {
            break;
        }
    }

    /* Flush any remaining PTY output before restoring terminal */
    while (!ringbuf_is_empty(&app.to_stdout)) {
        Str8 chunk = ringbuf_peek_contig(&app.to_stdout);
        ssize_t n = write(STDOUT_FILENO, chunk.data, chunk.len);
        if (n <= 0) break;
        ringbuf_consume(&app.to_stdout, (usize)n);
    }

    ev_free(&loop);
    ringbuf_free(&app.to_pty);
    ringbuf_free(&app.to_stdout);
    pty_close(&app.pty, true);
    sigpipe_close();
    tty_restore(&app.tty);
    scratch_release_thread();
    return 0;
}
