#include "test.h"
#include "machina/base.h"
#include "ipc.h"
#include "server.h"
#include "sys_tty.h"

#include <stdio.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

TEST(ipc_unix_socket_roundtrip_and_partial_frames) {
    char sock_path[128];
    snprintf(sock_path, sizeof(sock_path), "/tmp/spindle_test_ipc_%d.sock", (int)getpid());
    unlink(sock_path);

    int lfd = ipc_listen(sock_path);
    ASSERT_TRUE(lfd >= 0);

    int cfd = ipc_connect(sock_path, true);
    ASSERT_TRUE(cfd >= 0);

    int sfd = accept(lfd, NULL, NULL);
    ASSERT_TRUE(sfd >= 0);
    sys_fd_set_nonblock(sfd);

    Allocator alloc = heap_allocator();
    IpcConn client_c, server_c;
    ASSERT_TRUE(ipc_conn_init(&client_c, alloc, cfd, OS_KB(32)));
    ASSERT_TRUE(ipc_conn_init(&server_c, alloc, sfd, OS_KB(32)));

    /* Send two framed messages back-to-back */
    const char *m1 = "hello_daemon";
    const char *m2 = "second_frame";
    ASSERT_TRUE(ipc_conn_send(&client_c, IPC_CMD, m1, strlen(m1)));
    ASSERT_TRUE(ipc_conn_send(&client_c, IPC_INPUT, m2, strlen(m2)));
    ASSERT_TRUE(ipc_conn_flush_tx(&client_c));

    /* Read on server side */
    os_sleep_ms(10);
    ASSERT_TRUE(ipc_conn_read_rx(&server_c));

    IpcMsgType type = 0;
    ByteBuf payload;
    bytebuf_init(&payload, alloc);

    ASSERT_TRUE(ipc_conn_pop_msg(&server_c, &type, &payload));
    ASSERT_EQ(IPC_CMD, type);
    ASSERT_TRUE(str8_eq(bytebuf_str(&payload), str8_lit("hello_daemon")));

    ASSERT_TRUE(ipc_conn_pop_msg(&server_c, &type, &payload));
    ASSERT_EQ(IPC_INPUT, type);
    ASSERT_TRUE(str8_eq(bytebuf_str(&payload), str8_lit("second_frame")));

    ASSERT_FALSE(ipc_conn_pop_msg(&server_c, &type, &payload));

    bytebuf_free(&payload);
    ipc_conn_free(&client_c);
    ipc_conn_free(&server_c);
    close(lfd);
    unlink(sock_path);
}

TEST(server_session_persist_detach_and_kill) {
    char sock_path[128];
    snprintf(sock_path, sizeof(sock_path), "/tmp/spindle_test_srv_%d.sock", (int)getpid());
    unlink(sock_path);

    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid == 0) {
        int rc = server_run(sock_path, false);
        _exit(rc);
    }

    int fd = -1;
    for (int i = 0; i < 100 && fd < 0; ++i) {
        os_sleep_ms(10);
        fd = ipc_connect(sock_path, false);
    }
    ASSERT_TRUE(fd >= 0);

    /* Attach & create session "work" */
    u8 pkt[16];
    ipc_put_u16(pkt + 0, 80);
    ipc_put_u16(pkt + 2, 24);
    ipc_put_u16(pkt + 4, IPC_ATTACH_CREATE);
    memcpy(pkt + 6, "work", 4);
    ASSERT_TRUE(ipc_send_blocking(fd, IPC_ATTACH, pkt, 10));

    /* Expect initial IPC_RENDER frame containing "[work]" */
    IpcMsgType type = 0;
    ByteBuf payload;
    bytebuf_init(&payload, heap_allocator());
    ASSERT_TRUE(ipc_recv_blocking(fd, &type, &payload));
    ASSERT_EQ(IPC_RENDER, type);
    ASSERT_TRUE(str8_find(bytebuf_str(&payload), str8_lit("[work]")) >= 0);

    /* Detach client */
    ASSERT_TRUE(ipc_send_blocking(fd, IPC_DETACH, NULL, 0));
    ASSERT_TRUE(ipc_recv_blocking(fd, &type, &payload));
    ASSERT_EQ(IPC_EXIT, type);
    close(fd);

    /* Query `ls` via a second connection: session "work" must still be alive! */
    int fd2 = ipc_connect(sock_path, false);
    ASSERT_TRUE(fd2 >= 0);
    ASSERT_TRUE(ipc_send_blocking(fd2, IPC_CMD, "ls", 2));
    ASSERT_TRUE(ipc_recv_blocking(fd2, &type, &payload));
    ASSERT_EQ(IPC_RESP, type);
    ASSERT_TRUE(payload.len > 1u);
    ASSERT_EQ(0, payload.data[0]);
    ASSERT_TRUE(str8_find(bytebuf_str(&payload), str8_lit("work: 1 windows, 1 panes")) >= 0);
    close(fd2);

    /* Split pane vertically & create second window via IPC_CMD */
    int fds = ipc_connect(sock_path, false);
    ASSERT_TRUE(fds >= 0);
    ASSERT_TRUE(ipc_send_blocking(fds, IPC_CMD, "split v work", 12));
    ASSERT_TRUE(ipc_recv_blocking(fds, &type, &payload));
    ASSERT_EQ(0, payload.data[0]);
    close(fds);

    int fdw = ipc_connect(sock_path, false);
    ASSERT_TRUE(fdw >= 0);
    ASSERT_TRUE(ipc_send_blocking(fdw, IPC_CMD, "window new work editor", 22));
    ASSERT_TRUE(ipc_recv_blocking(fdw, &type, &payload));
    ASSERT_EQ(0, payload.data[0]);
    close(fdw);

    /* Confirm 2 windows, 3 panes */
    int fdl = ipc_connect(sock_path, false);
    ASSERT_TRUE(fdl >= 0);
    ASSERT_TRUE(ipc_send_blocking(fdl, IPC_CMD, "ls", 2));
    ASSERT_TRUE(ipc_recv_blocking(fdl, &type, &payload));
    ASSERT_EQ(0, payload.data[0]);
    ASSERT_TRUE(str8_find(bytebuf_str(&payload), str8_lit("work: 2 windows, 3 panes")) >= 0);
    close(fdl);

    /* Kill session "work" -> server exits cleanly */
    int fd3 = ipc_connect(sock_path, false);
    ASSERT_TRUE(fd3 >= 0);
    ASSERT_TRUE(ipc_send_blocking(fd3, IPC_CMD, "kill work", 9));
    ASSERT_TRUE(ipc_recv_blocking(fd3, &type, &payload));
    ASSERT_EQ(IPC_RESP, type);
    ASSERT_EQ(0, payload.data[0]);
    close(fd3);

    int status = 0;
    waitpid(pid, &status, 0);
    ASSERT_TRUE(WIFEXITED(status));
    ASSERT_EQ(0, WEXITSTATUS(status));

    bytebuf_free(&payload);
    unlink(sock_path);
}

int main(void) {
    RUN_TEST(ipc_unix_socket_roundtrip_and_partial_frames);
    RUN_TEST(server_session_persist_detach_and_kill);
    scratch_release_thread();
    return TEST_SUMMARY();
}
