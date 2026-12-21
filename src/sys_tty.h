/*
 * sys_tty.h - Host TTY raw mode, terminal sizing, and async-signal self-pipe.
 */
#ifndef SPINDLE_SYS_TTY_H
#define SPINDLE_SYS_TTY_H

#include "machina/base.h"
#include <termios.h>

typedef struct Tty {
    int            fd;
    struct termios orig;
    bool           in_raw;
    u16            cols;
    u16            rows;
} Tty;

typedef enum SigFlag {
    SIG_FLAG_NONE  = 0u,
    SIG_FLAG_WINCH = 1u << 0,
    SIG_FLAG_CHLD  = 1u << 1,
    SIG_FLAG_INT   = 1u << 2,
    SIG_FLAG_TERM  = 1u << 3,
    SIG_FLAG_HUP   = 1u << 4
} SigFlag;

bool sys_fd_set_nonblock(int fd);
bool sys_fd_set_cloexec(int fd);

bool tty_enter_raw(Tty *tty, int fd);
void tty_restore(Tty *tty);
bool tty_get_size(int fd, u16 *cols, u16 *rows);

/* Async-signal-safe self-pipe for integrating POSIX signals into poll(). */
bool sigpipe_init(void);
void sigpipe_close(void);
int  sigpipe_read_fd(void);
bool sigpipe_watch(u32 sig_flags);
u32  sigpipe_drain(void);

#endif /* SPINDLE_SYS_TTY_H */
