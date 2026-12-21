#include "ipc.h"
#include "sys_tty.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

void ipc_put_u16(u8 *dst, u16 v) {
    dst[0] = (u8)(v & 0xFFu);
    dst[1] = (u8)((v >> 8u) & 0xFFu);
}

void ipc_put_u32(u8 *dst, u32 v) {
    dst[0] = (u8)(v & 0xFFu);
    dst[1] = (u8)((v >> 8u) & 0xFFu);
    dst[2] = (u8)((v >> 16u) & 0xFFu);
    dst[3] = (u8)((v >> 24u) & 0xFFu);
}

u16 ipc_get_u16(const u8 *src) {
    return (u16)src[0] | ((u16)src[1] << 8u);
}

u32 ipc_get_u32(const u8 *src) {
    return (u32)src[0] |
           ((u32)src[1] << 8u) |
           ((u32)src[2] << 16u) |
           ((u32)src[3] << 24u);
}

void ipc_default_socket_path(char *out, usize out_cap) {
    if (!out || out_cap == 0u) return;
    const char *env_sock = getenv("SPINDLE_SOCKET");
    if (env_sock && env_sock[0] != '\0') {
        snprintf(out, out_cap, "%s", env_sock);
        return;
    }
    const char *spindle_env = getenv("SPINDLE");
    if (spindle_env && spindle_env[0] != '\0') {
        const char *comma = strchr(spindle_env, ',');
        usize slen = comma ? (usize)(comma - spindle_env) : strlen(spindle_env);
        if (slen > 0u && slen < out_cap) {
            memcpy(out, spindle_env, slen);
            out[slen] = '\0';
            return;
        }
    }
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    if (xdg && xdg[0] != '\0') {
        snprintf(out, out_cap, "%s/spindle.sock", xdg);
        return;
    }
    snprintf(out, out_cap, "/tmp/spindle-%u.sock", (unsigned)getuid());
}

static bool ipc__fill_addr(struct sockaddr_un *addr, const char *path) {
    if (!addr || !path || path[0] == '\0') return false;
    usize plen = strlen(path);
    if (plen >= sizeof(addr->sun_path)) return false;
    memset(addr, 0, sizeof(*addr));
    addr->sun_family = AF_UNIX;
    memcpy(addr->sun_path, path, plen + 1u);
    return true;
}

int ipc_connect(const char *path, bool nonblock) {
    struct sockaddr_un addr;
    if (!ipc__fill_addr(&addr, path)) return -1;

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sys_fd_set_cloexec(fd);

    if (connect(fd, (struct sockaddr *)&addr, (socklen_t)sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    if (nonblock) {
        sys_fd_set_nonblock(fd);
    }
    return fd;
}

int ipc_listen(const char *path) {
    struct sockaddr_un addr;
    if (!ipc__fill_addr(&addr, path)) return -1;

    /* Probe existing socket: if live server answers, refuse to clobber it */
    struct stat st;
    if (stat(path, &st) == 0) {
        int probe = ipc_connect(path, false);
        if (probe >= 0) {
            close(probe);
            return -1;
        }
        unlink(path);
    }

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sys_fd_set_cloexec(fd);
    sys_fd_set_nonblock(fd);

    if (bind(fd, (struct sockaddr *)&addr, (socklen_t)sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    chmod(path, 0600);
    if (listen(fd, 16) < 0) {
        close(fd);
        unlink(path);
        return -1;
    }
    return fd;
}

/* -------------------------------------------------------------------------
 * Non-Blocking Framed Connection
 * ------------------------------------------------------------------------- */

bool ipc_conn_init(IpcConn *c, Allocator alloc, int fd, usize tx_cap) {
    if (!c || fd < 0) return false;
    memset(c, 0, sizeof(*c));
    c->fd = fd;
    bytebuf_init(&c->rx, alloc);
    if (!ringbuf_init(&c->tx, alloc, tx_cap ? tx_cap : OS_KB(256))) {
        return false;
    }
    return true;
}

void ipc_conn_free(IpcConn *c) {
    if (!c) return;
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    bytebuf_free(&c->rx);
    ringbuf_free(&c->tx);
    c->closed = true;
}

bool ipc_conn_send(IpcConn *c, IpcMsgType type, const void *payload, usize len) {
    if (!c || c->closed || len > IPC_MAX_PAYLOAD) return false;
    if (ringbuf_avail(&c->tx) < IPC_HEADER_SIZE + len) {
        /* Try flushing once before giving up */
        ipc_conn_flush_tx(c);
        if (ringbuf_avail(&c->tx) < IPC_HEADER_SIZE + len) {
            return false;
        }
    }
    u8 hdr[IPC_HEADER_SIZE];
    ipc_put_u16(hdr + 0, IPC_MAGIC);
    ipc_put_u16(hdr + 2, (u16)type);
    ipc_put_u32(hdr + 4, (u32)len);
    ringbuf_write(&c->tx, hdr, IPC_HEADER_SIZE);
    if (len > 0u && payload) {
        ringbuf_write(&c->tx, payload, len);
    }
    return true;
}

bool ipc_conn_flush_tx(IpcConn *c) {
    if (!c || c->closed || c->fd < 0) return false;
    while (!ringbuf_is_empty(&c->tx)) {
        Str8 chunk = ringbuf_peek_contig(&c->tx);
        ssize_t n;
        do {
            n = write(c->fd, chunk.data, chunk.len);
        } while (n < 0 && errno == EINTR);
        if (n > 0) {
            ringbuf_consume(&c->tx, (usize)n);
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return true;
        } else {
            c->closed = true;
            return false;
        }
    }
    return true;
}

bool ipc_conn_read_rx(IpcConn *c) {
    if (!c || c->closed || c->fd < 0) return false;
    u8 tmp[8192];
    for (;;) {
        ssize_t n;
        do {
            n = read(c->fd, tmp, sizeof(tmp));
        } while (n < 0 && errno == EINTR);
        if (n > 0) {
            if (!bytebuf_push(&c->rx, tmp, (usize)n)) {
                c->closed = true;
                return false;
            }
            if ((usize)n < sizeof(tmp)) break;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else {
            c->closed = true;
            return false;
        }
    }
    return true;
}

bool ipc_conn_pop_msg(IpcConn *c, IpcMsgType *out_type, ByteBuf *out_payload) {
    if (!c || c->rx.len < IPC_HEADER_SIZE) return false;

    u16 magic = ipc_get_u16(c->rx.data + 0);
    u16 type  = ipc_get_u16(c->rx.data + 2);
    u32 len   = ipc_get_u32(c->rx.data + 4);

    if (magic != IPC_MAGIC || len > IPC_MAX_PAYLOAD) {
        c->closed = true;
        return false;
    }

    usize total = IPC_HEADER_SIZE + (usize)len;
    if (c->rx.len < total) return false;

    if (out_type) *out_type = (IpcMsgType)type;
    if (out_payload) {
        bytebuf_clear(out_payload);
        if (len > 0u) {
            bytebuf_push(out_payload, c->rx.data + IPC_HEADER_SIZE, (usize)len);
        }
    }

    usize rem = c->rx.len - total;
    if (rem > 0u) {
        memmove(c->rx.data, c->rx.data + total, rem);
    }
    c->rx.len = rem;
    return true;
}

/* -------------------------------------------------------------------------
 * Blocking Helpers
 * ------------------------------------------------------------------------- */

static bool ipc__write_exact(int fd, const void *buf, usize len) {
    const u8 *p = (const u8 *)buf;
    usize sent = 0u;
    while (sent < len) {
        ssize_t n;
        do {
            n = write(fd, p + sent, len - sent);
        } while (n < 0 && errno == EINTR);
        if (n <= 0) return false;
        sent += (usize)n;
    }
    return true;
}

static bool ipc__read_exact(int fd, void *buf, usize len) {
    u8 *p = (u8 *)buf;
    usize got = 0u;
    while (got < len) {
        ssize_t n;
        do {
            n = read(fd, p + got, len - got);
        } while (n < 0 && errno == EINTR);
        if (n <= 0) return false;
        got += (usize)n;
    }
    return true;
}

bool ipc_send_blocking(int fd, IpcMsgType type, const void *payload, usize len) {
    if (fd < 0 || len > IPC_MAX_PAYLOAD) return false;
    u8 hdr[IPC_HEADER_SIZE];
    ipc_put_u16(hdr + 0, IPC_MAGIC);
    ipc_put_u16(hdr + 2, (u16)type);
    ipc_put_u32(hdr + 4, (u32)len);
    if (!ipc__write_exact(fd, hdr, IPC_HEADER_SIZE)) return false;
    if (len > 0u && payload && !ipc__write_exact(fd, payload, len)) return false;
    return true;
}

bool ipc_recv_blocking(int fd, IpcMsgType *out_type, ByteBuf *out_payload) {
    if (fd < 0) return false;
    u8 hdr[IPC_HEADER_SIZE];
    if (!ipc__read_exact(fd, hdr, IPC_HEADER_SIZE)) return false;

    u16 magic = ipc_get_u16(hdr + 0);
    u16 type  = ipc_get_u16(hdr + 2);
    u32 len   = ipc_get_u32(hdr + 4);
    if (magic != IPC_MAGIC || len > IPC_MAX_PAYLOAD) return false;

    if (out_type) *out_type = (IpcMsgType)type;
    if (out_payload) {
        bytebuf_clear(out_payload);
        if (len > 0u) {
            if (!bytebuf_reserve(out_payload, len)) return false;
            if (!ipc__read_exact(fd, out_payload->data, len)) return false;
            out_payload->len = len;
        }
    } else if (len > 0u) {
        u8 sink[512];
        usize rem = len;
        while (rem > 0u) {
            usize take = OS_MIN(rem, sizeof(sink));
            if (!ipc__read_exact(fd, sink, take)) return false;
            rem -= take;
        }
    }
    return true;
}
