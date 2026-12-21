#include "machina/base.h"
#include "cli.h"

int main(int argc, char **argv) {
    int rc = cli_main(argc, argv);
    scratch_release_thread();
    return rc;
}
