#include "cli.h"
#include "client.h"
#include "config.h"
#include "ipc.h"
#include "server.h"
#include "util_buf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void cli__print_usage(void) {
    printf(
        "spindle %s - minimalist, hackable C99 terminal multiplexer\n\n"
        "Usage:\n"
        "  spindle                              attach or create default session\n"
        "  spindle new [-s name] [-d]           create session (optionally detached)\n"
        "  spindle attach [-t name]             attach to existing session\n"
        "  spindle ls                           list active sessions\n"
        "  spindle kill [-t name]               kill session\n"
        "  spindle rename [-t name] <new-name>  rename session\n"
        "  spindle split [-t name] [-v|-h]      split active pane (vert or horiz)\n"
        "  spindle window [-t name] <subcmd>    new [name] | next | prev | kill | rename <n> | select <i>\n"
        "  spindle send [-t name] <keys...>     send text/keys (Enter, Escape, Tab, C-x)\n"
        "  spindle server                       run daemon in foreground\n"
        "  spindle -v | --version               print version\n",
        SPINDLE_VERSION
    );
}

/* Extracts default session name from $SPINDLE=<socket>,<session>,<pane_id> */
static void cli__env_session(char *out, usize out_cap) {
    out[0] = '\0';
    const char *env = getenv("SPINDLE");
    if (!env) return;
    const char *c1 = strchr(env, ',');
    if (!c1) return;
    c1++;
    const char *c2 = strchr(c1, ',');
    usize len = c2 ? (usize)(c2 - c1) : strlen(c1);
    if (len > 0u && len < out_cap) {
        memcpy(out, c1, len);
        out[len] = '\0';
    }
}

static void cli__append_key_token(ByteBuf *out, const char *tok) {
    if (strcmp(tok, "Enter") == 0 || strcmp(tok, "CR") == 0) {
        bytebuf_push_byte(out, '\r');
    } else if (strcmp(tok, "Escape") == 0 || strcmp(tok, "Esc") == 0) {
        bytebuf_push_byte(out, 0x1Bu);
    } else if (strcmp(tok, "Tab") == 0) {
        bytebuf_push_byte(out, '\t');
    } else if (strcmp(tok, "Space") == 0) {
        bytebuf_push_byte(out, ' ');
    } else if (strcmp(tok, "BSpace") == 0) {
        bytebuf_push_byte(out, 0x7Fu);
    } else if (tok[0] == 'C' && tok[1] == '-' && tok[2] != '\0' && tok[3] == '\0') {
        char ch = tok[2];
        if (ch >= 'a' && ch <= 'z') {
            bytebuf_push_byte(out, (u8)(ch - 'a' + 1));
        } else if (ch >= 'A' && ch <= 'Z') {
            bytebuf_push_byte(out, (u8)(ch - 'A' + 1));
        } else {
            bytebuf_push_cstr(out, tok);
        }
    } else {
        bytebuf_push_cstr(out, tok);
    }
}

int cli_main(int argc, char **argv) {
    char socket_path[256];
    ipc_default_socket_path(socket_path, sizeof(socket_path));

    char env_sess[64];
    cli__env_session(env_sess, sizeof(env_sess));

    if (argc <= 1) {
        return client_attach(socket_path, NULL, true);
    }

    const char *cmd = argv[1];
    if (strcmp(cmd, "-v") == 0 || strcmp(cmd, "--version") == 0) {
        printf("spindle %s\n", SPINDLE_VERSION);
        return 0;
    }
    if (strcmp(cmd, "-h") == 0 || strcmp(cmd, "--help") == 0) {
        cli__print_usage();
        return 0;
    }
    if (strcmp(cmd, "server") == 0) {
        return server_run(socket_path, false);
    }

    if (strcmp(cmd, "new") == 0) {
        const char *name = NULL;
        bool detached = false;
        for (int i = 2; i < argc; ++i) {
            if (strcmp(argv[i], "-d") == 0) {
                detached = true;
            } else if ((strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "-t") == 0) && i + 1 < argc) {
                name = argv[++i];
            } else if (argv[i][0] != '-') {
                name = argv[i];
            }
        }
        if (detached) {
            char line[128];
            snprintf(line, sizeof(line), "new %s", name ? name : "");
            return client_run_cmd_autospawn(socket_path, line, true);
        }
        return client_attach(socket_path, name, true);
    }

    if (strcmp(cmd, "attach") == 0 || strcmp(cmd, "a") == 0) {
        const char *name = NULL;
        for (int i = 2; i < argc; ++i) {
            if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) name = argv[++i];
            else if (argv[i][0] != '-') name = argv[i];
        }
        return client_attach(socket_path, name, false);
    }

    if (strcmp(cmd, "ls") == 0) {
        return client_run_cmd(socket_path, "ls");
    }

    if (strcmp(cmd, "kill") == 0) {
        const char *target = env_sess;
        for (int i = 2; i < argc; ++i) {
            if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) target = argv[++i];
            else if (argv[i][0] != '-') target = argv[i];
        }
        char line[128];
        snprintf(line, sizeof(line), "kill %s", target);
        return client_run_cmd(socket_path, line);
    }

    if (strcmp(cmd, "rename") == 0) {
        const char *target = env_sess;
        const char *new_name = NULL;
        for (int i = 2; i < argc; ++i) {
            if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) target = argv[++i];
            else if (argv[i][0] != '-') new_name = argv[i];
        }
        if (!new_name) {
            fprintf(stderr, "spindle rename: missing new name\n");
            return 1;
        }
        char line[192];
        snprintf(line, sizeof(line), "rename %s %s",
                 target[0] ? target : "-", new_name);
        return client_run_cmd(socket_path, line);
    }

    if (strcmp(cmd, "split") == 0) {
        const char *target = env_sess;
        char dir = 'v';
        for (int i = 2; i < argc; ++i) {
            if (strcmp(argv[i], "-h") == 0) dir = 'h';
            else if (strcmp(argv[i], "-v") == 0) dir = 'v';
            else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) target = argv[++i];
        }
        char line[128];
        snprintf(line, sizeof(line), "split %c %s", dir, target);
        return client_run_cmd(socket_path, line);
    }

    if (strcmp(cmd, "window") == 0 || strcmp(cmd, "win") == 0) {
        const char *target = env_sess;
        const char *sub    = "new";
        const char *arg    = "";
        int pos = 0;
        for (int i = 2; i < argc; ++i) {
            if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
                target = argv[++i];
            } else if (pos == 0) {
                sub = argv[i];
                pos++;
            } else if (pos == 1) {
                arg = argv[i];
                pos++;
            }
        }
        char line[192];
        snprintf(line, sizeof(line), "window %s %s %s",
                 sub, target[0] ? target : "-", arg);
        return client_run_cmd(socket_path, line);
    }

    if (strcmp(cmd, "send") == 0) {
        const char *target = env_sess;
        int i = 2;
        if (i + 1 < argc && strcmp(argv[i], "-t") == 0) {
            target = argv[i + 1];
            i += 2;
        }
        if (i >= argc) {
            fprintf(stderr, "spindle send: missing keys\n");
            return 1;
        }

        ByteBuf line;
        bytebuf_init(&line, heap_allocator());
        bytebuf_push_fmt(&line, "send %s ", target[0] ? target : "-");
        for (; i < argc; ++i) {
            cli__append_key_token(&line, argv[i]);
        }
        bytebuf_push_byte(&line, '\0');
        int rc = client_run_cmd_raw(socket_path, line.data, line.len - 1u);
        bytebuf_free(&line);
        return rc;
    }

    fprintf(stderr, "spindle: unknown command '%s'\n", cmd);
    cli__print_usage();
    return 1;
}
