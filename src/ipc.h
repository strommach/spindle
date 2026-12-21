/*
 * ipc.h - Unix domain socket transport and length-prefixed binary framing.
 */
#ifndef SPINDLE_IPC_H
#define SPINDLE_IPC_H

#include "machina/base.h"
#include "util_buf.h"
#include "util_ring.h"

#define IPC_MAGIC       0x5350u /* 'S', 'P' */
#define IPC_HEADER_SIZE 8u
#define IPC_MAX_PAYLOAD (4u * 1024u * 1024u)

typedef enum IpcMsgType {
    IPC_ATTACH = 1, /* u16 cols, u16 rows, u16 flags, char name[] */
    IPC_DETACH = 2, /* empty                                      */
    IPC_INPUT  = 3, /* raw stdin bytes                            */
    IPC_RESIZE = 4, /* u16 cols, u16 rows                         */
    IPC_RENDER = 5, /* raw ANSI bytes (+ OSC 52)                  */
    IPC_CMD    = 6, /* UTF-8 command string                       */
    IPC_RESP   = 7, /* u8 status (0=ok, 1=err), UTF-8 body        */
    IPC_EXIT   = 8  /* UTF-8 reason string                        */
} IpcMsgType;

typedef enum IpcAttachFlags {
    IPC_ATTACH_CREATE = 1u << 0
} IpcAttachFlags;

typedef struct IpcConn {
    int     fd;
    ByteBuf rx;
    RingBuf tx;
    bool    closed;
} IpcConn;

/* Resolves default socket path ($SPINDLE_SOCKET > $XDG_RUNTIME_DIR > /tmp). */
void ipc_default_socket_path(char *out, usize out_cap);

/* Creates and listens on an AF_UNIX socket (cleans stale socket if unused). */
int  ipc_listen(const char *path);

/* Connects to an AF_UNIX socket. Returns fd >= 0 or -1 on failure. */
int  ipc_connect(const char *path, bool nonblock);

/* Non-blocking framed connection helpers */
bool  ipc_conn_init(IpcConn *c, Allocator alloc, int fd, usize tx_cap);
void  ipc_conn_free(IpcConn *c);
bool  ipc_conn_send(IpcConn *c, IpcMsgType type, const void *payload, usize len);
bool  ipc_conn_flush_tx(IpcConn *c);
bool  ipc_conn_read_rx(IpcConn *c);

/* Decodes next complete message from rx buffer into `out_payload` (copied).
 * Returns true if a message was popped, false if incomplete or error. */
bool  ipc_conn_pop_msg(IpcConn *c, IpcMsgType *out_type, ByteBuf *out_payload);

/* Blocking helpers for short-lived CLI RPC calls */
bool  ipc_send_blocking(int fd, IpcMsgType type, const void *payload, usize len);
bool  ipc_recv_blocking(int fd, IpcMsgType *out_type, ByteBuf *out_payload);

/* Little-endian packing helpers */
void  ipc_put_u16(u8 *dst, u16 v);
void  ipc_put_u32(u8 *dst, u32 v);
u16   ipc_get_u16(const u8 *src);
u32   ipc_get_u32(const u8 *src);

#endif /* SPINDLE_IPC_H */
