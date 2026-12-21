#include "sys_tty.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

bool sys_fd_set_nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

bool sys_fd_set_cloexec(int fd) {
    int flags = fcntl(fd, F_GETFD, 0);
    if (flags < 0) return false;
    return fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}

/* Global pointer for atexit safety restore */
static Tty *tty__active = NULL;
static bool tty__atexit_registered = false;

static void tty__atexit_restore(void) {
    if (tty__active && tty__active->in_raw) {
        tcsetattr(tty__active->fd, TCSAFLUSH, &tty__active->orig);
        tty__active->in_raw = false;
    }
}

bool tty_get_size(int fd, u16 *cols, u16 *rows) {
    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    if (ioctl(fd, TIOCGWINSZ, &ws) < 0 || ws.ws_col == 0 || ws.ws_row == 0) {
        return false;
    }
    if (cols) *cols = ws.ws_col;
    if (rows) *rows = ws.ws_row;
    return true;
}

bool tty_enter_raw(Tty *tty, int fd) {
    if (!tty || fd < 0 || !isatty(fd)) return false;
    memset(tty, 0, sizeof(*tty));
    tty->fd = fd;

    if (tcgetattr(fd, &tty->orig) < 0) return false;

    struct termios raw = tty->orig;
    raw.c_iflag &= (tcflag_t)~(IGNBRK | BRKINT | PARMRK | ISTRIP |
                               INLCR | IGNCR | ICRNL | IXON);
    raw.c_oflag &= (tcflag_t)~(OPOST);
    raw.c_lflag &= (tcflag_t)~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    raw.c_cflag &= (tcflag_t)~(CSIZE | PARENB);
    raw.c_cflag |= CS8;
    raw.c_cc[VMIN]  = 1;
    raw.c_cc[VTIME] = 0;

    if (tcsetattr(fd, TCSAFLUSH, &raw) < 0) return false;

    tty->in_raw = true;
    if (!tty_get_size(fd, &tty->cols, &tty->rows)) {
        tty->cols = 80;
        tty->rows = 24;
    }

    tty__active = tty;
    if (!tty__atexit_registered) {
        atexit(tty__atexit_restore);
        tty__atexit_registered = true;
    }
    return true;
}

void tty_restore(Tty *tty) {
    if (!tty || !tty->in_raw) return;
    tcsetattr(tty->fd, TCSAFLUSH, &tty->orig);
    tty->in_raw = false;
    if (tty__active == tty) {
        tty__active = NULL;
    }
}

/* -------------------------------------------------------------------------
 * Signal Self-Pipe
 * ------------------------------------------------------------------------- */

static int sigpipe__fds[2] = { -1, -1 };

static u8 sigpipe__signo_to_byte(int sig) {
    switch (sig) {
        case SIGWINCH: return (u8)SIG_FLAG_WINCH;
        case SIGCHLD:  return (u8)SIG_FLAG_CHLD;
        case SIGINT:   return (u8)SIG_FLAG_INT;
        case SIGTERM:  return (u8)SIG_FLAG_TERM;
        case SIGHUP:   return (u8)SIG_FLAG_HUP;
        default:       return 0u;
    }
}

static void sigpipe__handler(int sig) {
    int saved = errno;
    if (sigpipe__fds[1] >= 0) {
        u8 b = sigpipe__signo_to_byte(sig);
        if (b != 0u) {
            ssize_t r = write(sigpipe__fds[1], &b, 1u);
            OS_DISCARD(r);
        }
    }
    errno = saved;
}

bool sigpipe_init(void) {
    if (sigpipe__fds[0] >= 0) return true;
    if (pipe(sigpipe__fds) < 0) {
        sigpipe__fds[0] = sigpipe__fds[1] = -1;
        return false;
    }
    if (!sys_fd_set_nonblock(sigpipe__fds[0]) ||
        !sys_fd_set_nonblock(sigpipe__fds[1]) ||
        !sys_fd_set_cloexec(sigpipe__fds[0]) ||
        !sys_fd_set_cloexec(sigpipe__fds[1])) {
        sigpipe_close();
        return false;
    }
    return true;
}

void sigpipe_close(void) {
    if (sigpipe__fds[0] >= 0) close(sigpipe__fds[0]);
    if (sigpipe__fds[1] >= 0) close(sigpipe__fds[1]);
    sigpipe__fds[0] = -1;
    sigpipe__fds[1] = -1;
}

int sigpipe_read_fd(void) {
    return sigpipe__fds[0];
}

static bool sigpipe__install_one(int sig) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigpipe__handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    return sigaction(sig, &sa, NULL) == 0;
}

bool sigpipe_watch(u32 sig_flags) {
    if (sigpipe__fds[0] < 0 && !sigpipe_init()) return false;
    if ((sig_flags & SIG_FLAG_WINCH) && !sigpipe__install_one(SIGWINCH)) return false;
    if ((sig_flags & SIG_FLAG_CHLD)  && !sigpipe__install_one(SIGCHLD))  return false;
    if ((sig_flags & SIG_FLAG_INT)   && !sigpipe__install_one(SIGINT))   return false;
    if ((sig_flags & SIG_FLAG_TERM)  && !sigpipe__install_one(SIGTERM))  return false;
    if ((sig_flags & SIG_FLAG_HUP)   && !sigpipe__install_one(SIGHUP))   return false;
    return true;
}

u32 sigpipe_drain(void) {
    if (sigpipe__fds[0] < 0) return 0u;
    u32 mask = 0u;
    u8  buf[64];
    for (;;) {
        ssize_t n = read(sigpipe__fds[0], buf, sizeof(buf));
        if (n <= 0) break;
        for (ssize_t i = 0; i < n; ++i) {
            mask |= (u32)buf[i];
        }
    }
    return mask;
}
