#include "sys_pty.h"
#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

#if OS_MACOS
    #include <util.h>
#elif OS_LINUX
    #include <pty.h>
#else
    #include <termios.h>
#endif

static bool pty__set_nonblock_cloexec(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return false;
    int fdflags = fcntl(fd, F_GETFD, 0);
    if (fdflags < 0) return false;
    if (fcntl(fd, F_SETFD, fdflags | FD_CLOEXEC) < 0) return false;
    return true;
}

static void pty__reset_signals(void) {
    static const int sigs[] = {
        SIGHUP, SIGINT, SIGQUIT, SIGPIPE, SIGALRM, SIGTERM,
        SIGCHLD, SIGWINCH, SIGTSTP, SIGTTIN, SIGTTOU
    };
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    for (usize i = 0; i < OS_ARRAY_COUNT(sigs); ++i) {
        sigaction(sigs[i], &sa, NULL);
    }
    sigset_t empty;
    sigemptyset(&empty);
    sigprocmask(SIG_SETMASK, &empty, NULL);
}

bool pty_spawn(Pty *pty, u16 cols, u16 rows, const char *const *argv,
               const char *cwd, const char *const *extra_env) {
    if (!pty) return false;
    memset(pty, 0, sizeof(*pty));
    pty->master_fd = -1;
    pty->child_pid = -1;

    if (cols == 0) cols = 80;
    if (rows == 0) rows = 24;

    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    ws.ws_col = cols;
    ws.ws_row = rows;

    int master_fd = -1;
    int slave_fd  = -1;
    if (openpty(&master_fd, &slave_fd, NULL, NULL, &ws) < 0) {
        return false;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(master_fd);
        close(slave_fd);
        return false;
    }

    if (pid == 0) {
        /* Child process */
        close(master_fd);
        pty__reset_signals();

        if (setsid() < 0) _exit(126);
        if (ioctl(slave_fd, TIOCSCTTY, 0) < 0) _exit(126);

        if (dup2(slave_fd, STDIN_FILENO)  < 0) _exit(126);
        if (dup2(slave_fd, STDOUT_FILENO) < 0) _exit(126);
        if (dup2(slave_fd, STDERR_FILENO) < 0) _exit(126);
        if (slave_fd > STDERR_FILENO) close(slave_fd);

        if (cwd && cwd[0] != '\0') {
            if (chdir(cwd) != 0) {
                /* Best-effort; fall back to inherited cwd */
            }
        }

        setenv("TERM", SPINDLE_DEFAULT_TERM, 1);
        setenv("COLORTERM", "truecolor", 1);

        if (extra_env) {
            for (usize i = 0; extra_env[i] != NULL; ++i) {
                const char *eq = strchr(extra_env[i], '=');
                if (eq && eq > extra_env[i]) {
                    usize klen = (usize)(eq - extra_env[i]);
                    char key[128];
                    if (klen < sizeof(key)) {
                        memcpy(key, extra_env[i], klen);
                        key[klen] = '\0';
                        setenv(key, eq + 1, 1);
                    }
                }
            }
        }

        if (argv && argv[0]) {
            execvp(argv[0], (char *const *)argv);
        } else {
            const char *shell = getenv("SHELL");
            if (!shell || shell[0] == '\0') shell = "/bin/sh";
            char *default_argv[2];
            default_argv[0] = (char *)shell;
            default_argv[1] = NULL;
            execvp(shell, default_argv);
        }
        _exit(127);
    }

    /* Parent process */
    close(slave_fd);
    if (!pty__set_nonblock_cloexec(master_fd)) {
        close(master_fd);
        kill(pid, SIGHUP);
        waitpid(pid, NULL, 0);
        return false;
    }

    pty->master_fd = master_fd;
    pty->child_pid = pid;
    pty->cols      = cols;
    pty->rows      = rows;
    pty->exited    = false;
    return true;
}

bool pty_resize(Pty *pty, u16 cols, u16 rows) {
    if (!pty || pty->master_fd < 0) return false;
    if (cols == 0) cols = 1;
    if (rows == 0) rows = 1;
    if (pty->cols == cols && pty->rows == rows) return true;

    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    ws.ws_col = cols;
    ws.ws_row = rows;
    if (ioctl(pty->master_fd, TIOCSWINSZ, &ws) < 0) {
        return false;
    }
    pty->cols = cols;
    pty->rows = rows;
    return true;
}

isize pty_read(Pty *pty, void *buf, usize len) {
    if (!pty || pty->master_fd < 0 || !buf || len == 0u) return -1;
    ssize_t n;
    do {
        n = read(pty->master_fd, buf, len);
    } while (n < 0 && errno == EINTR);

    if (n > 0) return (isize)n;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
    return -1; /* EOF or EIO (slave closed) */
}

isize pty_write(Pty *pty, const void *buf, usize len) {
    if (!pty || pty->master_fd < 0 || (!buf && len > 0u)) return -1;
    if (len == 0u) return 0;
    ssize_t n;
    do {
        n = write(pty->master_fd, buf, len);
    } while (n < 0 && errno == EINTR);

    if (n >= 0) return (isize)n;
    if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
    return -1;
}

bool pty_poll_exit(Pty *pty) {
    if (!pty) return true;
    if (pty->exited) return true;
    if (pty->child_pid <= 0) {
        pty->exited = true;
        return true;
    }
    int status = 0;
    pid_t r = waitpid(pty->child_pid, &status, WNOHANG);
    if (r == pty->child_pid) {
        pty->exited      = true;
        pty->exit_status = status;
        return true;
    }
    if (r < 0 && errno == ECHILD) {
        pty->exited = true;
        return true;
    }
    return false;
}

void pty_close(Pty *pty, bool send_hup) {
    if (!pty) return;
    if (pty->master_fd >= 0) {
        close(pty->master_fd);
        pty->master_fd = -1;
    }
    if (!pty->exited && pty->child_pid > 0) {
        if (send_hup) {
            kill(pty->child_pid, SIGHUP);
        }
        pty_poll_exit(pty);
    }
}
