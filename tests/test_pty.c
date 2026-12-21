#include "test.h"
#include "machina/base.h"
#include "event.h"
#include "sys_pty.h"
#include "sys_tty.h"
#include "util_buf.h"

#include <signal.h>

typedef struct ReadCtx {
    Pty     *pty;
    ByteBuf *out;
    bool     eof;
} ReadCtx;

static void on_pty_read(int fd, u32 revents, void *ctx) {
    OS_DISCARD(fd);
    ReadCtx *rc = (ReadCtx *)ctx;
    if (revents & (EV_READ | EV_HUP)) {
        u8 tmp[512];
        isize n = pty_read(rc->pty, tmp, sizeof(tmp));
        if (n > 0) {
            bytebuf_push(rc->out, tmp, (usize)n);
        } else if (n < 0) {
            rc->eof = true;
        }
    }
}

TEST(pty_spawn_read_and_exit) {
    Pty pty;
    const char *argv[] = { "/bin/sh", "-c", "printf 'hello_spindle_%s\\n' \"$SPINDLE_TEST\"", NULL };
    const char *env[]  = { "SPINDLE_TEST=42", NULL };
    ASSERT_TRUE(pty_spawn(&pty, 80, 24, argv, NULL, env));

    ByteBuf out;
    bytebuf_init(&out, heap_allocator());

    EventLoop loop;
    ev_init(&loop, heap_allocator());

    ReadCtx rc = { &pty, &out, false };
    u64 deadline = os_time_ns() + 3000000000ULL;
    while (!rc.eof && os_time_ns() < deadline) {
        ev_clear(&loop);
        ev_add(&loop, pty.master_fd, EV_READ, on_pty_read, &rc);
        ev_poll(&loop, 100);
        if (pty_poll_exit(&pty)) {
            /* Drain any buffered bytes */
            u8 tmp[512];
            isize dn;
            while ((dn = pty_read(&pty, tmp, sizeof(tmp))) > 0) {
                bytebuf_push(&out, tmp, (usize)dn);
            }
            break;
        }
    }

    Str8 s = bytebuf_str(&out);
    ASSERT_TRUE(str8_find(s, str8_lit("hello_spindle_42")) >= 0);

    ev_free(&loop);
    bytebuf_free(&out);
    pty_close(&pty, false);
}

TEST(pty_resize_propagates) {
    Pty pty;
    const char *argv[] = { "/bin/sh", "-c", "stty size", NULL };
    ASSERT_TRUE(pty_spawn(&pty, 100, 33, argv, NULL, NULL));
    ASSERT_TRUE(pty_resize(&pty, 100, 33));

    ByteBuf out;
    bytebuf_init(&out, heap_allocator());
    EventLoop loop;
    ev_init(&loop, heap_allocator());

    ReadCtx rc = { &pty, &out, false };
    u64 deadline = os_time_ns() + 3000000000ULL;
    while (!rc.eof && os_time_ns() < deadline) {
        ev_clear(&loop);
        ev_add(&loop, pty.master_fd, EV_READ, on_pty_read, &rc);
        ev_poll(&loop, 100);
    }

    Str8 s = bytebuf_str(&out);
    ASSERT_TRUE(str8_find(s, str8_lit("33 100")) >= 0);

    ev_free(&loop);
    bytebuf_free(&out);
    pty_close(&pty, false);
}

TEST(sigpipe_captures_winch) {
    ASSERT_TRUE(sigpipe_watch(SIG_FLAG_WINCH));
    sigpipe_drain();

    raise(SIGWINCH);
    u32 flags = sigpipe_drain();
    ASSERT_TRUE((flags & SIG_FLAG_WINCH) != 0u);
    ASSERT_EQ(0, sigpipe_drain());

    sigpipe_close();
}

int main(void) {
    RUN_TEST(pty_spawn_read_and_exit);
    RUN_TEST(pty_resize_propagates);
    RUN_TEST(sigpipe_captures_winch);
    scratch_release_thread();
    return TEST_SUMMARY();
}
