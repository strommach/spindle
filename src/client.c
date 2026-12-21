#include "client.h"
#include "config.h"
#include "event.h"
#include "ipc.h"
#include "server.h"
#include "sys_tty.h"
#include "util_buf.h"
#include "util_ring.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct ClientApp {
    Tty     tty;
    IpcConn ipc;
    RingBuf to_stdout;
    ByteBuf msg_buf;
    char    exit_msg[128];
    bool    running;
} ClientApp;

static int client__connect_or_spawn(const char *socket_path, bool allow_spawn) {
    int fd = ipc_connect(socket_path, true);
    if (fd >= 0 || !allow_spawn) return fd;

    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int rc = server_run(socket_path, true);
        _exit(rc);
    }

    /* Wait up to 2 seconds for daemon to bind & listen */
    for (int i = 0; i < 200; ++i) {
        os_sleep_ms(10);
        fd = ipc_connect(socket_path, true);
        if (fd >= 0) return fd;
    }
    return -1;
}

static void client__on_stdin(int fd, u32 revents, void *ctx) {
    ClientApp *app = (ClientApp *)ctx;
    if (revents & (EV_READ | EV_HUP)) {
        u8 buf[4096];
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n > 0) {
            ipc_conn_send(&app->ipc, IPC_INPUT, buf, (usize)n);
            ipc_conn_flush_tx(&app->ipc);
        } else if (n == 0) {
            app->running = false;
        }
    }
}

static void client__on_server_io(int fd, u32 revents, void *ctx) {
    OS_DISCARD(fd);
    ClientApp *app = (ClientApp *)ctx;

    if (revents & (EV_READ | EV_HUP | EV_ERR)) {
        if (!ipc_conn_read_rx(&app->ipc)) {
            app->running = false;
        }
        IpcMsgType type = 0;
        while (ipc_conn_pop_msg(&app->ipc, &type, &app->msg_buf)) {
            if (type == IPC_RENDER) {
                if (app->msg_buf.len > 0u) {
                    ringbuf_write(&app->to_stdout, app->msg_buf.data, app->msg_buf.len);
                }
            } else if (type == IPC_EXIT) {
                usize n = OS_MIN(app->msg_buf.len, sizeof(app->exit_msg) - 1u);
                if (n > 0u) memcpy(app->exit_msg, app->msg_buf.data, n);
                app->exit_msg[n] = '\0';
                app->running = false;
            }
        }
    }
    if ((revents & EV_WRITE) && !app->ipc.closed) {
        if (!ipc_conn_flush_tx(&app->ipc)) {
            app->running = false;
        }
    }
}

static void client__on_stdout(int fd, u32 revents, void *ctx) {
    ClientApp *app = (ClientApp *)ctx;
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

static void client__on_signal(int fd, u32 revents, void *ctx) {
    OS_DISCARD(fd);
    OS_DISCARD(revents);
    ClientApp *app = (ClientApp *)ctx;
    u32 flags = sigpipe_drain();
    if (flags & SIG_FLAG_WINCH) {
        u16 cols = 0, rows = 0;
        if (tty_get_size(STDIN_FILENO, &cols, &rows)) {
            app->tty.cols = cols;
            app->tty.rows = rows;
            u8 buf[4];
            ipc_put_u16(buf + 0, cols);
            ipc_put_u16(buf + 2, rows);
            ipc_conn_send(&app->ipc, IPC_RESIZE, buf, sizeof(buf));
            ipc_conn_flush_tx(&app->ipc);
        }
    }
    if (flags & (SIG_FLAG_TERM | SIG_FLAG_HUP)) {
        ipc_conn_send(&app->ipc, IPC_DETACH, NULL, 0u);
        ipc_conn_flush_tx(&app->ipc);
        app->running = false;
    }
}

int client_attach(const char *socket_path, const char *session_name, bool create_if_missing) {
    signal(SIGPIPE, SIG_IGN);

    ClientApp app;
    memset(&app, 0, sizeof(app));
    app.running = true;

    if (!isatty(STDIN_FILENO)) {
        fprintf(stderr, "spindle: stdin is not a TTY\n");
        return 1;
    }

    int fd = client__connect_or_spawn(socket_path, create_if_missing);
    if (fd < 0) {
        fprintf(stderr, "spindle: no server running on %s\n", socket_path);
        return 1;
    }

    if (!tty_enter_raw(&app.tty, STDIN_FILENO)) {
        close(fd);
        fprintf(stderr, "spindle: failed to enter raw TTY mode\n");
        return 1;
    }
    if (!sigpipe_watch(SIG_FLAG_WINCH | SIG_FLAG_TERM | SIG_FLAG_HUP)) {
        tty_restore(&app.tty);
        close(fd);
        return 1;
    }

    Allocator alloc = heap_allocator();
    ipc_conn_init(&app.ipc, alloc, fd, OS_KB(64));
    ringbuf_init(&app.to_stdout, alloc, OS_KB(512));
    bytebuf_init(&app.msg_buf, alloc);

    /* Send IPC_ATTACH(cols, rows, flags, name) */
    u8 attach_pkt[72];
    ipc_put_u16(attach_pkt + 0, app.tty.cols);
    ipc_put_u16(attach_pkt + 2, app.tty.rows);
    ipc_put_u16(attach_pkt + 4, create_if_missing ? (u16)IPC_ATTACH_CREATE : 0u);
    usize nlen = 0u;
    if (session_name && session_name[0] != '\0') {
        nlen = OS_MIN(strlen(session_name), (usize)63u);
        memcpy(attach_pkt + 6, session_name, nlen);
    }
    ipc_conn_send(&app.ipc, IPC_ATTACH, attach_pkt, 6u + nlen);
    ipc_conn_flush_tx(&app.ipc);

    /* Enter alternate screen & SGR mouse click reporting on host terminal */
#if SPINDLE_ENABLE_MOUSE
    const char *enter_seq = "\x1b[?1049h\x1b[?1000h\x1b[?1006h";
#else
    const char *enter_seq = "\x1b[?1049h";
#endif
    ringbuf_write(&app.to_stdout, enter_seq, strlen(enter_seq));

    EventLoop loop;
    ev_init(&loop, alloc);

    while (app.running) {
        ev_clear(&loop);
        ev_add(&loop, sigpipe_read_fd(), EV_READ, client__on_signal, &app);
        ev_add(&loop, STDIN_FILENO, EV_READ, client__on_stdin, &app);

        u32 sev = EV_READ;
        if (!ringbuf_is_empty(&app.ipc.tx)) sev |= EV_WRITE;
        ev_add(&loop, app.ipc.fd, sev, client__on_server_io, &app);

        if (!ringbuf_is_empty(&app.to_stdout)) {
            ev_add(&loop, STDOUT_FILENO, EV_WRITE, client__on_stdout, &app);
        }

        if (ev_poll(&loop, 250) < 0) break;
    }

#if SPINDLE_ENABLE_MOUSE
    const char *leave_seq = "\x1b[?1006l\x1b[?1000l\x1b[0m\x1b[?25h\x1b[?1049l";
#else
    const char *leave_seq = "\x1b[0m\x1b[?25h\x1b[?1049l";
#endif
    ssize_t wr = write(STDOUT_FILENO, leave_seq, strlen(leave_seq));
    OS_DISCARD(wr);

    ev_free(&loop);
    bytebuf_free(&app.msg_buf);
    ringbuf_free(&app.to_stdout);
    ipc_conn_free(&app.ipc);
    sigpipe_close();
    tty_restore(&app.tty);

    if (app.exit_msg[0] != '\0') {
        printf("%s\n", app.exit_msg);
    }
    return 0;
}

static int client__run_cmd_impl(const char *socket_path, const void *data, usize len, bool autospawn) {
    signal(SIGPIPE, SIG_IGN);
    int fd = ipc_connect(socket_path, false);
    if (fd < 0 && autospawn) {
        pid_t pid = fork();
        if (pid == 0) {
            int rc = server_run(socket_path, true);
            _exit(rc);
        }
        if (pid > 0) {
            for (int i = 0; i < 200; ++i) {
                os_sleep_ms(10);
                fd = ipc_connect(socket_path, false);
                if (fd >= 0) break;
            }
        }
    }
    if (fd < 0) {
        fprintf(stderr, "spindle: no server running on %s\n", socket_path);
        return 1;
    }

    if (!ipc_send_blocking(fd, IPC_CMD, data, len)) {
        close(fd);
        fprintf(stderr, "spindle: failed to send command\n");
        return 1;
    }

    IpcMsgType type = 0;
    ByteBuf resp;
    bytebuf_init(&resp, heap_allocator());
    int rc = 1;
    if (ipc_recv_blocking(fd, &type, &resp) && type == IPC_RESP && resp.len >= 1u) {
        u8 status = resp.data[0];
        if (resp.len > 1u) {
            FILE *dst = (status == 0u) ? stdout : stderr;
            fwrite(resp.data + 1, 1u, resp.len - 1u, dst);
        }
        rc = (status == 0u) ? 0 : 1;
    } else {
        fprintf(stderr, "spindle: invalid server response\n");
    }

    bytebuf_free(&resp);
    close(fd);
    return rc;
}

int client_run_cmd(const char *socket_path, const char *cmd_str) {
    return client__run_cmd_impl(socket_path, cmd_str, strlen(cmd_str), false);
}

int client_run_cmd_raw(const char *socket_path, const void *data, usize len) {
    return client__run_cmd_impl(socket_path, data, len, false);
}

int client_run_cmd_autospawn(const char *socket_path, const char *cmd_str, bool autospawn) {
    return client__run_cmd_impl(socket_path, cmd_str, strlen(cmd_str), autospawn);
}
