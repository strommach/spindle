/*
 * sys_pty.h - POSIX pseudo-terminal spawning, resizing, and non-blocking I/O.
 */
#ifndef SPINDLE_SYS_PTY_H
#define SPINDLE_SYS_PTY_H

#include "machina/base.h"
#include <sys/types.h>

typedef struct Pty {
    int   master_fd;
    pid_t child_pid;
    u16   cols;
    u16   rows;
    bool  exited;
    int   exit_status;
} Pty;

/* Spawns a child command (or $SHELL if argv == NULL) inside a new PTY.
 * extra_env is an optional NULL-terminated array of "KEY=VAL" strings. */
bool  pty_spawn(Pty *pty, u16 cols, u16 rows, const char *const *argv,
                const char *cwd, const char *const *extra_env);

/* Updates PTY window size via TIOCSWINSZ. */
bool  pty_resize(Pty *pty, u16 cols, u16 rows);

/* Non-blocking read: > 0 bytes read, 0 on EAGAIN, -1 on EOF/EIO/error. */
isize pty_read(Pty *pty, void *buf, usize len);

/* Non-blocking write: > 0 bytes written, 0 on EAGAIN, -1 on error. */
isize pty_write(Pty *pty, const void *buf, usize len);

/* Non-blocking waitpid check; returns true if child has exited. */
bool  pty_poll_exit(Pty *pty);

/* Closes master FD; if send_hup is true and child is alive, sends SIGHUP. */
void  pty_close(Pty *pty, bool send_hup);

#endif /* SPINDLE_SYS_PTY_H */
