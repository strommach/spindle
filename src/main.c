#include "machina/base.h"
#include "client.h"
#include "config.h"
#include "ipc.h"
#include "server.h"

#include <stdio.h>
#include <string.h>

static void print_usage(void) {
    printf(
        "spindle %s - minimalist C99 terminal multiplexer\n"
        "Usage:\n"
        "  spindle                  attach or create default session\n"
        "  spindle new [-s name]    create and attach to named session\n"
        "  spindle attach [-t name] attach to existing session\n"
        "  spindle ls               list active sessions\n"
        "  spindle kill [-t name]   kill session\n"
        "  spindle server           run server in foreground\n"
        "  spindle -v | --version   print version\n",
        SPINDLE_VERSION
    );
}

int main(int argc, char **argv) {
    char socket_path[256];
    ipc_default_socket_path(socket_path, sizeof(socket_path));

    int rc = 0;
    if (argc <= 1) {
        rc = client_attach(socket_path, NULL, true);
    } else if (strcmp(argv[1], "-v") == 0 || strcmp(argv[1], "--version") == 0) {
        printf("spindle %s\n", SPINDLE_VERSION);
    } else if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
        print_usage();
    } else if (strcmp(argv[1], "server") == 0) {
        rc = server_run(socket_path, false);
    } else if (strcmp(argv[1], "new") == 0) {
        const char *name = NULL;
        if (argc >= 4 && strcmp(argv[2], "-s") == 0) name = argv[3];
        else if (argc >= 3 && argv[2][0] != '-') name = argv[2];
        rc = client_attach(socket_path, name, true);
    } else if (strcmp(argv[1], "attach") == 0 || strcmp(argv[1], "a") == 0) {
        const char *name = NULL;
        if (argc >= 4 && strcmp(argv[2], "-t") == 0) name = argv[3];
        else if (argc >= 3 && argv[2][0] != '-') name = argv[2];
        rc = client_attach(socket_path, name, false);
    } else if (strcmp(argv[1], "ls") == 0) {
        rc = client_run_cmd(socket_path, "ls");
    } else if (strcmp(argv[1], "kill") == 0) {
        const char *name = "";
        if (argc >= 4 && strcmp(argv[2], "-t") == 0) name = argv[3];
        else if (argc >= 3 && argv[2][0] != '-') name = argv[2];
        char cmd[128];
        snprintf(cmd, sizeof(cmd), "kill %s", name);
        rc = client_run_cmd(socket_path, cmd);
    } else {
        fprintf(stderr, "spindle: unknown command '%s'\n", argv[1]);
        print_usage();
        rc = 1;
    }

    scratch_release_thread();
    return rc;
}
