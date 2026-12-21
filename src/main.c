#include "machina/base.h"
#include "config.h"

#include <stdio.h>

int main(int argc, char **argv) {
    OS_DISCARD(argc);
    OS_DISCARD(argv);
    printf("spindle %s\n", SPINDLE_VERSION);
    scratch_release_thread();
    return 0;
}
