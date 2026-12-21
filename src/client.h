/*
 * client.h - Thin attached TTY client and CLI RPC runner.
 */
#ifndef SPINDLE_CLIENT_H
#define SPINDLE_CLIENT_H

#include "machina/base.h"

/* Attaches the current TTY to `session_name` (or default if NULL/empty).
 * Auto-spawns a background daemon if `create_if_missing` is true and no
 * server is currently listening on `socket_path`. */
int client_attach(const char *socket_path, const char *session_name, bool create_if_missing);

/* Sends a control command (`IPC_CMD`) to the running server and prints output. */
int client_run_cmd(const char *socket_path, const char *cmd_str);
int client_run_cmd_raw(const char *socket_path, const void *data, usize len);
int client_run_cmd_autospawn(const char *socket_path, const char *cmd_str, bool autospawn);

#endif /* SPINDLE_CLIENT_H */
