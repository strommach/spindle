/*
 * server.h - Spindle background daemon owning sessions, PTYs, and client IPC.
 */
#ifndef SPINDLE_SERVER_H
#define SPINDLE_SERVER_H

#include "machina/base.h"

/* Runs the Spindle server on `socket_path`.
 * If `daemonize` is true, detaches from controlling terminal into background.
 * Returns 0 on clean shutdown, non-zero on startup failure. */
int server_run(const char *socket_path, bool daemonize);

#endif /* SPINDLE_SERVER_H */
